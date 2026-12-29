// The Switch frontend: start-up, VBlank pacing, the two 3DS screens drawn into a 1280x720 framebuffer, Joy-Con / Pro Controller input,
// the touch screen as the bottom screen, the console's keyboard applet for the game's keyboard, and the HOME menu.
//
// Graphics are the runtime's software rasterizer (gpu/raster.cpp, which has NEON paths for AArch64). The game's 3DS screens come out of
// guest memory, are converted to RGBA here and scaled to the chosen layout.
//
// Files on the SD card (RECOMP_GAME_NAME is set by tools/switch/build_switch.py):
//   sdmc:/switch/3ds-nx/<game>.nro         this program, with the game's recompiled code linked in
//   sdmc:/3ds-nx/games/<game>/             exheader.bin, code.bin, romfs.bin, exefs/ (the game's files, from your own dump), and
//                                          system_archives/ (the shared font, Mii data, bad-word list, from your own 3DS)
//   sdmc:/3ds-nx/saves/<title id>/         saves and log.txt
//
// Controls: as on a 3DS (Plus = Start, Minus = Select); ZL/ZR as L/R, or as the Circle Pad Pro's when a game reads it; right stick =
// C-stick. Touch the screen where the bottom screen is drawn. L-stick press: a pointer on the bottom screen (docked play), moved by the
// left stick, ZR touches; L-stick press again gives the stick back to the game (as Toronja has it). R-stick press: the next screen
// layout (of the ones the menu chose). + and - pressed together: the options menu; held together 6 s, the game closes cleanly.
#include <dirent.h>
#include <malloc.h>
#include <switch.h>

#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <typeinfo>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_iface.h"
#include "cheats.h"
#include "clocks_switch.h"
#include "controls_switch.h"
#include "sleep_switch.h"
#include "process_switch.h"
#include "frontend.h"
#include "heap_given.h"
#include "gpu_iface.h"
#include "kernel.h"
#include "launch_switch.h"
#include "output_size.h"
#include "layout_editor.h"
#include "layouts_switch.h"
#include "picture.h"
#include "leave_switch.h"
#include "loader.h"
#include "localplay.h"
#include "service.h"
#include "services/languages.h"
#include "services/services.h"
#include "trace.h"
#include "gpu/texpack.h"
namespace gpu {
void shader_jit_close();  // shader_jit.h: the memory of the shaders made native on the console
}
#include "settings.h"
#include "share_switch.h"
#include "ui_switch.h"
#include "../filters/filters.h"
namespace xfer {
void start();  // transfer_switch.cpp: the file server
void stop();
}
namespace prof {
void start();  // prof_switch.cpp: the sampling profiler
void stop();
void in_frames();  // with the slow frames in the detailed log, where the game's code was
void register_current(const char *name);
}
#include "swkbd.h"
#ifdef TORONJA_DESKTOP
#include "../desktop/platform.h"
#endif

#ifndef RECOMP_GAME_NAME
#define RECOMP_GAME_NAME "game"
#endif
// The game's short name: its folder in sdmc:/3ds-nx/games. The NRO with no game inside (build_switch.py --universal, docs/universal-nro.md)
// reads it from the card, and the game's code with it (game_module.cpp)
#ifdef RECOMP_UNIVERSAL
#include "game_module.h"
#include "games_menu.h"
#include "../direct/gb.h"
#include "../direct/nds.h"
#include "../direct/system_files.h"
#include "usb_switch.h"
#include "home_switch.h"
static std::string universal_game;
static const char *game_name() { return universal_game.c_str(); }
#else
static const char *game_name() { return RECOMP_GAME_NAME; }
#endif

using namespace std::chrono;

// libnx: an application's exit goes through the applet manager (_appletSelfExit), even from an NRO, instead of back to the Homebrew loader
extern "C" u32 __nx_applet_exit_mode = 1;

std::string g_save_base = CARD "/3ds-nx/saves";
char **g_argv;
#ifdef RECOMP_UNIVERSAL
static std::string g_return;  // --return: the menu it was started from, CARD "/..."
static std::string g_self;  // this NRO, when the game was chosen in its own list: "Close game" goes back to that list
#endif
std::string g_start_game;

// ---------------------------------------------------------------- cores
// Core 0: this thread (VBlank), input, audio and presenting. Core 1: guest code (one guest thread runs at a time). Core 2: the GPU thread,
// which rasterizes in software and needs a core to itself. Core 3 is the system's.
static void pin_to(int core) { svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, 1u << core); }
static bool profiling;  // (cfg.profile, for the game's threads as they start)
bool switch_profiling() { return profiling; }
void switch_guest_thread_started() {
    pin_to(1);
    prof::register_current("guest");  // (always: the menu can start the profiler later)
}

// sdmc:/3ds-nx/switch.txt, "name = value" lines, read at start: settings no menu shows, and where a game's options start before it has
// its own (launch_switch.cpp keeps those per game, in sdmc:/3ds-nx/launch/<game>.txt; no menu writes switch.txt)
static struct {
    // internal resolution, times the 3DS's (1-5): gl_backend.cpp's gl_set_scale. What a console holds without a drop in most games
#ifdef __SWITCH2__
    int res_handheld = 3, res_docked = 4;
#else
    int res_handheld = 2, res_docked = 3;
#endif
    bool show_fps = false;
    bool gpu_effects = true;  // pictures the game makes into textures (frame copies, effects) kept on the GPU; 0: through memory
    int layout = 0;                        // the screens' layout (layouts below)
    bool gl = true;      // renderer = gl|soft: the GPU through OpenGL (gl_backend.cpp), or the runtime's software rasterizer
    int preload = 0;     // preload = 0|1: the last sessions' shaders made before the game starts (a bar), or while it runs (a notice)
    bool display_beat = true;  // display_beat = 0|1: the VBlanks by a timer of 59.83 a second, or the display's own (beat)
    int vsync = 0;       // vsync = 0|1: eglSwapBuffers doesn't wait for the display, or does (gl_backend.cpp)
    int uber = 1;        // uber = 0|1: a new fragment state compiled on the spot (a stutter), or drawn at once with the uber shader
    int gpu_vs = k_desktop ? 0 : 1;  // gpu_vs = 0|1|2: vertex programs on the CPU, on the GPU (gl_draw), or on the GPU with each checked once
#ifdef TORONJA_DESKTOP
    bool async_shaders = true;    // (a PC's driver takes 0.1 to 0.2 s for one the first time, and shares them between threads)
#else
    bool async_shaders = false;   // async_shaders = 0|1: stages made on the GPU thread, one a frame (a stutter each), or on a thread of their own
#endif
    int profile = 0;             // profile = 1: where the GPU thread and the game's threads spend their time, in the log (prof_switch.cpp)
    int transfer = 0;            // transfer = 1: a file server on the network while the game runs (transfer_switch.cpp)
    int gpu_threads = 3;         // the rasterizer's threads, the GPU thread included (gpu.cpp's GPU_THREADS)
    std::vector<int> worker_cores{0, 1};  // the core of each worker after the GPU thread (core 2)
    bool textures = true;  // textures = 0|1: texture packs from sdmc:/3ds-nx/textures/<title id>/ (runtime/gpu/texpack.cpp; gl renderer only)
    int texture_mb = 256;  // texture_mb: the texture pack's decoded pictures kept in memory
    bool mods = true;      // mods = 0|1: sdmc:/3ds-nx/mods/<title id>/romfs/ files over the game's (runtime/services/fs.cpp)
    bool shader_bar = true;  // shader_bar = 0|1: a bar at the bottom while shaders are made during the game (what a stutter then is)
    int aspect = 0;        // the top screen's proportions (aspect.h, layouts::shape): 5:3, 16:9 with a wider view, 16:9 stretched
    int aspect_bottom = 0; // and the bottom one's, from 4:3
    int output = 0;        // the lines of the picture sent to a television: 0 its own (gl_backend.cpp's output_size)
    int dyn_res = 0;       // dynamic resolution (gl_backend.cpp's dyn_step): 0 off, 1 down to 75% of the one chosen, 2 down to 50%
    // Nothing here changes the console's clocks (the user, 2026-12-09: left to the tools that exist, sys-clk and the like; the menu had
    // an overclocking view for a day). They are read: for the menu's recommendation and for show_stats.
    bool show_res = false;    // General > Show resolution: what the game is drawn at, under the frame rate
    bool show_stats = false;  // General > Show clocks and load: the CPU, GPU and memory clocks and how busy each is
    int log_level = LOG_NORMAL;  // the log (rt.h): the game's own option, Advanced > Log
    // Controls: what a click of each stick does (0 nothing, 1 the pointer, 2 the next layout, 3 the menu, 4 the screens changed over,
    // 5 the 3DS's lid) and the stick that moves the pointer (0 the right one, 1 the left one)
    int l3_action = 1, r3_action = 2, pointer_stick = 0;
    controls::Map buttons;
    controls::Combos combos;
    bool sleep_lid = true;  // the console's sleep is the lid closed
    layouts::Overlay overlay;
    int fast_loads = 0;   // Advanced > Loads: fs.cpp's fast loads, 0 as on a 3DS to 3 the fastest
    bool one_eye = true;  // Advanced > One eye: the top screen's second pass left undrawn (gsp.cpp)
    int second_core = -1;  // Advanced > Second core (kernel.cpp's beside): -1 the game's own choice (its render.txt), 0 off, 1 on
    int start_view = 0;   // Advanced > Start screen: 0 the game's 3D banner, 1 its icon (launch_switch.cpp)
    bool new_3ds = false;  // Advanced > New 3DS: the game is told the console is one (its C-stick and ZL/ZR); from the next start
    // in-between frames (gl_backend.cpp's fps60): 0 off, 1 a game at a steady 30 shown at 60, 2 a 60 fps game's drops filled too, 3 up to
    // 120 a second where the display has them (Switch 2), 4 a 30 fps game's drops filled, up to 30, 5 always 30 (launch_switch.h's names)
    int fps60 = 0;
    bool cheats = true;    // the cheats that are on are done (cheats.cpp)
    int fsr = 0;           // the screens enlarged by FSR 1 (gl_backend.cpp's gl_set_fsr): 0 off, 1 on, 2 on and sharper, 3 the lighter one
    std::string filter;    // the screens drawn through a filter (port/filters): its file's name, "" none
    int local_play = 1;  // Advanced > Local play: 0 off, 1 local wireless (LDN), 2 the local network (localplay_switch.cpp); from the next start
    // shader_wait = 0-4: what a draw does while its shader is made (gl_backend.cpp's gl_set_shader_wait, 2026-12-08). 0: as before
    // (uber and async_shaders decide); the rest make it on a background thread, the draw meanwhile 1: left out, 2: with the uber
    // shader or left out, 3: with the uber or a similar state's shader, 4: waited for shader_wait_ms a frame (1-100), then as 3.
    // The menu's Advanced has it too ("Shader compile"), for the session.
    int shader_wait = 0, shader_wait_ms = 4;
    // peek = a,b,...: guest words (hex addresses, up to 8) read at every VBlank, a line in the log each time one changes (500 lines at
    // most): for finding what a game or a mod keeps in memory, as the PC build's RECOMP_PEEK
    std::vector<u32> peek;
} cfg;
static int shader_wait_file;  // switch.txt's shader_wait: what "Restore default options" goes back to
static void read_config() {
    FILE *f = fopen(CARD "/3ds-nx/switch.txt", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char key[64], val[128];
        if (line[0] == '#' || sscanf(line, " %63[a-z_] = %127[^\r\n]", key, val) != 2) continue;
        const std::string k = key;
        if (k == "gpu_threads") cfg.gpu_threads = std::clamp(atoi(val), 1, 4);
        else if (k == "renderer") cfg.gl = strncmp(val, "soft", 4) != 0;
        else if (k == "gpu_vs") cfg.gpu_vs = std::clamp(atoi(val), 0, 2);
        else if (k == "uber") cfg.uber = std::clamp(atoi(val), 0, 1);
        else if (k == "transfer") cfg.transfer = std::clamp(atoi(val), 0, 1);
        else if (k == "save_base") g_save_base = val;  // (a test's own folder of saves, e.g. to start as a card that never ran the game)
        else if (k == "profile") cfg.profile = std::clamp(atoi(val), 0, 2);
        else if (k == "display_beat") cfg.display_beat = atoi(val) != 0;
        else if (k == "vsync") cfg.vsync = std::clamp(atoi(val), 0, 1);
        else if (k == "preload") cfg.preload = std::clamp(atoi(val), 0, 1);
        else if (k == "async_shaders") cfg.async_shaders = atoi(val) != 0;
        else if (k == "res_handheld") cfg.res_handheld = std::clamp(atoi(val), 1, launch::k_res_most);
        else if (k == "res_docked") cfg.res_docked = std::clamp(atoi(val), 1, launch::k_res_most);
        else if (k == "show_fps") cfg.show_fps = atoi(val) != 0;
        else if (k == "gpu_effects") cfg.gpu_effects = atoi(val) != 0;
        else if (k == "layout") cfg.layout = std::clamp(atoi(val), 0, layouts::MAX_LAYOUTS - 1);  // (held to the game's count at start)
        else if (k == "textures") cfg.textures = atoi(val) != 0;
        else if (k == "texture_mb") cfg.texture_mb = std::clamp(atoi(val), 32, 2048);
        else if (k == "mods") cfg.mods = atoi(val) != 0;
        else if (k == "shader_bar") cfg.shader_bar = atoi(val) != 0;
        else if (k == "dynamic_res") cfg.dyn_res = std::clamp(atoi(val), 0, 2);
        else if (k == "aspect") cfg.aspect = std::clamp(atoi(val), 0, aspect::k_3ds - 1);
        else if (k == "aspect_bottom") cfg.aspect_bottom = std::clamp(atoi(val), 0, aspect::k_3ds - 1);
        else if (k == "output") cfg.output = output::known(atoi(val)) ? atoi(val) : 0;
        else if (k == "shader_wait") cfg.shader_wait = shader_wait_file = std::clamp(atoi(val), 0, 4);
        else if (k == "shader_wait_ms") cfg.shader_wait_ms = std::clamp(atoi(val), 1, 100);
        else if (k == "peek") {
            for (char *p = strtok(val, ", "); p && cfg.peek.size() < 8; p = strtok(nullptr, ", ")) cfg.peek.push_back((u32)strtoul(p, nullptr, 16));
        } else if (k == "worker_cores") {
            cfg.worker_cores.clear();
            for (char *p = strtok(val, ", "); p; p = strtok(nullptr, ", ")) cfg.worker_cores.push_back(std::clamp(atoi(p), 0, 2));
        }
    }
    fclose(f);
}
namespace gpu {
void gl_set_scale(u32 handheld, u32 docked);  // gl_backend.cpp
void gl_set_output(int lines);                // gl_backend.cpp: the picture sent to a television; 0 its own size
extern std::atomic<bool> widen_on;           // pica.h: more of the 3D scenes at the sides
extern std::atomic<float> bottom_room;       // the bottom screen's: how much wider it may be shown
float gl_bottom_wider(u32 vaddr);            // how much wider than its 4:3 the picture there was drawn
int gl_output_lines();                       // and what it is now
void gl_overlay_bounds(int x0, int y0, int x1, int y1);  // gl_backend.cpp: what of the overlay isn't clear
void gl_set_picture(const unsigned *px, unsigned serial, bool front);  // gl_backend.cpp: what the layout has around the screens
void gl_set_dynamic_res(int mode);            // gl_backend.cpp: 0 off, 1 down to 75% of the resolution chosen, 2 down to 50%
u32 gl_dynamic_quarters();                   // gl_backend.cpp: what it is at now, in quarters of the 3DS's size; 0: at the one chosen
bool gl_gpu_limited(u32 *pct, u32 *per100);   // gl_backend.cpp: the GPU is what holds the game under its pace now (measured)
int gl_cpu_limited(u32 *busy, u32 *per100);   // gl_backend.cpp: 1 the game's own code is, 2 our GPU thread is (measured), 0 neither
void gl_menu_open(bool open);                 // gl_backend.cpp: shaders waiting are made while it's open
void gl_set_effects(bool on);                 // gl_backend.cpp: frame copies into textures on the GPU, or through memory
void gl_set_shader_wait(int method, int ms);  // gl_backend.cpp: what a draw does while its shader is made (shader_wait)
void gl_log_frame();                          // gl_backend.cpp: the next frame's draws into the log
void gl_precise_position(int how);             // gl_backend.cpp: "precise" on vertex programs' positions (the game's render.txt)
void gl_reset_caches();                       // gl_backend.cpp: textures, samplers, tables and shaders made again
void gl_runtime_shaders(u32 *waiting, u32 *made);  // gl_backend.cpp: shaders made during the game: waiting, made so far
void gl_depth_clamp(bool on);                 // gl_backend.cpp: depth past the near and far planes clamped, not clipped (the menu's)
void gl_compare_vertex(bool on);              // gl_backend.cpp: each vertex program's GPU result beside the CPU's, in the log
void gl_fps60_set(int mode);                  // gl_backend.cpp: the 60 fps option (frames kept while it is on)
void gl_set_filter(const std::string &text);  // gl_backend.cpp: the screens drawn through a filter (port/filters), "" none
bool gl_filter_refused();                    // its text doesn't compile
void gl_measured(u32 *shown_us, u32 *all_us);  // gl_backend.cpp: what the screens' drawing, and everything, takes the GPU while the menu is open
void gl_set_fsr(int mode);                    // gl_backend.cpp: the screens enlarged by FSR 1: 0 off, 1 on, 2 sharper, 3 the lighter one
bool gl_fps60_blend(u32 top_vaddr, float t, int slot);  // gl_backend.cpp: an in-between picture of the top screen, t of the way, kept in slot
bool gl_fps60_hold(u32 top_vaddr);            // gl_backend.cpp: the top screen as it is, kept (picture 3)
void gl_fps60_show(int slot);                 // gl_backend.cpp: the next gl_present shows that picture on the top screen (-1: the game's)
int gl_test_mode();  // gl_backend.cpp: the test it is running, -1 none
void gl_preload_progress(u32 *done, u32 *total);  // gl_backend.cpp: the last sessions' shaders made so far, of how many
}

// The clocks really running, as the watchdog's clocks line reads them (CPU, GPU, memory, in Hz; 0 for one that can't be read)
static void console_clocks(u32 hz[3]) { clocks::read(hz); }

bool switch_gl_enabled() { return cfg.gl; }
int switch_gpu_vs_mode() { return k_desktop && !cfg.gpu_vs && cfg.fps60 ? 1 : cfg.gpu_vs; }  // (the frames in between are made of the GPU's draws)
int switch_uber_mode() { return cfg.uber; }
int switch_vsync() { return cfg.vsync; }
int switch_preload_mode() { return cfg.preload; }
bool switch_async_shaders() { return cfg.async_shaders; }  // gl_backend.cpp asks, at its first GL work

// GPU workers (gpu.cpp's pool, which declares this at global scope): tid 1, 2, ... after the GPU thread
void switch_gpu_worker_started(u32 tid) {
    const int core = tid >= 1 && tid - 1 < cfg.worker_cores.size() ? cfg.worker_cores[tid - 1] : 0;
    pin_to(core);
    LOG("[switch] GPU worker %u on core %d\n", tid, core);
}

// higher than the rest of our threads (0x3B, libnx's default; lower is higher): sound that's late is heard
static void raise_priority() { svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C); }

// measured for the watchdog: time the GPU thread spends on the game's command lists, and how often a guest thread wants the CPU.
// Running totals since 2026-12-08: the watchdog and switch_busy_window each take the difference since their own last reading.
static std::atomic<u64> gpu_busy_ns{0};
static std::atomic<u32> guest_samples{0}, guest_busy_samples{0};
static std::atomic<u32> frames_awaited{0}, frames_lost{0};  // wait_for_frame: the VBlanks that waited for a frame, and those that did in vain

// The same two measures for gl_backend.cpp's windows (pace_step, on the GPU thread: the CPU's verdict there): since the last
// call, the GPU thread's time in command lists as % of the time passed, and the % of the hid thread's samples (234 a second) at
// which a guest thread had the CPU. A window with under half a second of samples says 0 for the guest: too few to judge by.
void switch_busy_window(u32 *render_pct, u32 *guest_pct) {
    static u64 t_last, busy_last;
    static u32 s_last, b_last;
    const u64 now = armTicksToNs(armGetSystemTick()), busy = gpu_busy_ns.load();
    const u32 s = guest_samples.load(), b = guest_busy_samples.load();
    const u64 wall = now - t_last;
    const u32 ds = s - s_last;
    *render_pct = t_last && wall ? (u32)((busy - busy_last) * 100 / wall) : 0;
    *guest_pct = ds >= 117 ? std::min<u32>((b - b_last) * 100 / ds, 100) : 0;
    t_last = now, busy_last = busy, s_last = s, b_last = b;
}

// threads of our own with a stack size we choose (libnx's default pthread stack is small for the rasterizer)
template <class F>
static void spawn(F fn, size_t stack, int core) {
    struct Box {
        F fn;
        int core;
    };
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
    pthread_t pt;
    auto *box = new Box{fn, core};
    pthread_create(&pt, &attr, [](void *p) -> void * {
        auto *b = (Box *)p;
        pin_to(b->core);
        b->fn();
        delete b;
        return nullptr;
    }, box);
    pthread_detach(pt);
    pthread_attr_destroy(&attr);
}

// the console's time zone, for loader.cpp's local clock
long switch_utc_offset() {
    TimeCalendarTime cal;
    TimeCalendarAdditionalInfo info;
    u64 now = 0;
    if (R_FAILED(timeGetCurrentTime(TimeType_UserSystemClock, &now))) return 0;
    if (R_FAILED(timeToCalendarTimeWithMyRule(now, &cal, &info))) return 0;
    return info.offset;
}

// ---------------------------------------------------------------- the GPU thread
static std::mutex gpu_m;
static std::condition_variable gpu_cv;
static bool gpu_wake;

namespace kernel {
void frontend_wake() {
    {
        std::lock_guard<std::mutex> lk(gpu_m);
        gpu_wake = true;
    }
    gpu_cv.notify_one();
}
}  // namespace kernel
void frontend_live_text(const std::string &) {}
void frontend_live_key(const std::string &) {}
u32 host_mask(const char *) { return 0; }
void watch_report() {}

static void log_memory(const char *when) {
    LOG("[switch] guest memory at %p to %p\n", (void *)g_mem, (void *)(g_mem + 0x20010000u));  // (to place a crash report's addresses)
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    LOG("[switch] memory %s: %llu MB used of %llu MB\n", when, (unsigned long long)(used >> 20), (unsigned long long)(total >> 20));
}

// what ended the program, in the log: an exception nobody caught, or a call to exit()
static void on_terminate() {
    std::string what = "no exception";
    if (auto e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception &x) {
            what = std::string(typeid(x).name()) + ": " + x.what();
        } catch (...) {
            what = "an exception that isn't a std::exception";
        }
    }
    LOG("[switch] std::terminate: %s\n", what.c_str());
    clocks::release();
    rt_log_crash("std::terminate");  // (crashes only: the lines kept in memory; and every level: to the card now)
    _exit(3);
}
static void on_exit() {
    LOG("[switch] exit() was called\n");
    clocks::release();
    rt_log_sync();
}

void frontend_init() {
    log_memory("before the GPU");
    LOG("[switch] start: GPU (gpu::init)\n");
    gpu::init();
    LOG("[switch] start: audio (audio::init)\n");
    audio::init();
    log_memory("after audio");
}

static nanoseconds gpu_wait();    // below: how long this thread may sleep without being woken
static void gl_present_if_due();  // below: with the GPU renderer, this thread also draws the screens (it holds the GL context)
static bool gl_presents;          // that renderer is on: no present_thread

// Closing: _exit closes vi and nvservices while this thread may still present (eglSwapBuffers) or draw: game K, busy to the last,
// closed with an Atmosphere fatal error 2349-0004 (libnx's binder) at each + and - (2026-12-03); game Z3, idle then, didn't. So it
// stops first, between command lists (gpu_park, gpu_parked).
static std::atomic<bool> gpu_park{false}, gpu_parked{false};
static std::atomic<bool> gpu_close{false}, gpu_closed{false};  // then, going back to the menu: the renderer's memory and the GPU given back
namespace gpu { void switch_renderer_close(); void card_threads_close(); }  // gl_backend.cpp

static void gpu_thread() {
    for (;;) {
        if (gpu_park) {
            leave::stay();
            gpu_parked = true;
            while (!gpu_close) svcSleepThread(5000000);
            if (gl_presents) gpu::switch_renderer_close();
            gpu_closed = true;
            return;
        }
        {
            std::unique_lock<std::mutex> lk(gpu_m);
            gpu_cv.wait_for(lk, gpu_wait(), [] { return gpu_wake; });
            gpu_wake = false;
        }
        const u64 t0 = armTicksToNs(armGetSystemTick());
        kernel::gsp_process_gx();
        gpu_busy_ns += armTicksToNs(armGetSystemTick()) - t0;
        if (gl_presents) {
            kernel::gx_break = false;
            gl_present_if_due();
            if (kernel::gsp_gx_pending()) kernel::frontend_wake();  // (what the picture came before)
        }
    }
}

// ---------------------------------------------------------------- screen layouts
// layouts_switch.h: the eight every game has, then the game's own (its layouts.txt, made in the PC tool)
using layouts::Layout;
using layouts::Rect;
static std::atomic<int> layout_index{0};
static void wide_follow_layout();  // (more of the game in a 16:9 top screen)

// the pointer, in bottom-screen pixels, while it's on (L3, docked play): shown until pointer_until (~0 while on, 0 off)
static std::atomic<int> pointer_x{160}, pointer_y{120};
static std::atomic<u64> pointer_until{0};
static bool pointer_on;           // (the hid thread's)
static float pointer_fx = 160, pointer_fy = 120;

// ---------------------------------------------------------------- input
static u32 map_buttons(u64 h, bool z_too) {
    u32 b = 0;
    if (h & HidNpadButton_A) b |= BTN_A;
    if (h & HidNpadButton_B) b |= BTN_B;
    if (h & HidNpadButton_Minus) b |= BTN_SELECT;
    if (h & HidNpadButton_Plus) b |= BTN_START;
    if (h & HidNpadButton_Right) b |= BTN_RIGHT;
    if (h & HidNpadButton_Left) b |= BTN_LEFT;
    if (h & HidNpadButton_Up) b |= BTN_UP;
    if (h & HidNpadButton_Down) b |= BTN_DOWN;
    if (h & (HidNpadButton_R | (z_too ? HidNpadButton_ZR : 0))) b |= BTN_R;
    if (h & (HidNpadButton_L | (z_too ? HidNpadButton_ZL : 0))) b |= BTN_L;
    if (h & HidNpadButton_X) b |= BTN_X;
    if (h & HidNpadButton_Y) b |= BTN_Y;
    return b;
}

// the pad's bits as controls_switch.h numbers the buttons, and back
static constexpr u64 k_pad_bits[controls::BUTTONS] = {
    HidNpadButton_A, HidNpadButton_B, HidNpadButton_X, HidNpadButton_Y, HidNpadButton_Up, HidNpadButton_Down, HidNpadButton_Left, HidNpadButton_Right,
    HidNpadButton_L, HidNpadButton_R, HidNpadButton_Plus, HidNpadButton_Minus, HidNpadButton_ZL, HidNpadButton_ZR, HidNpadButton_StickL, HidNpadButton_StickR};
static u32 pad_bits(u64 held) {
    u32 b = 0;
    for (int i = 0; i < controls::BUTTONS; i++)
        if (held & k_pad_bits[i]) b |= 1u << i;
    return b;
}
static u64 bits_pad(u32 bits) {
    u64 h = 0;
    for (int i = 0; i < controls::BUTTONS; i++)
        if (bits >> i & 1) h |= k_pad_bits[i];
    return h;
}

static s16 stick_axis(s32 v, float scale) {
    if (std::abs(v) < 3000) return 0;  // dead zone
    return (s16)std::clamp((int)lroundf(v * scale / JOYSTICK_MAX), -(int)scale, (int)scale);
}

// The game's keyboard: the console's own keyboard applet, which blocks, on a thread of its own
static std::atomic<bool> kb_busy{false};
static void keyboard_thread(swkbd::Request req) {
    SwkbdConfig kbd;
    char out[512] = {};
    bool ok = false;
    if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
        swkbdConfigMakePresetDefault(&kbd);
        if (req.numpad) swkbdConfigSetType(&kbd, SwkbdType_NumPad);
        if (req.password) swkbdConfigMakePresetPassword(&kbd);
        if (!req.initial.empty()) swkbdConfigSetInitialText(&kbd, req.initial.c_str());
        if (!req.hint.empty()) swkbdConfigSetGuideText(&kbd, req.hint.c_str());
        if (!req.ok.empty()) swkbdConfigSetOkButtonText(&kbd, req.ok.c_str());
        if (req.max_len > 0) swkbdConfigSetStringLenMax(&kbd, (u32)req.max_len);
        ok = R_SUCCEEDED(swkbdShow(&kbd, out, sizeof out));
        swkbdClose(&kbd);
    }
    // a keyboard the game can't cancel gets back what it started with
    if (!ok && !req.can_cancel) swkbd::finish(req.initial, true);
    else swkbd::finish(ok ? std::string(out) : std::string(), ok);
    kb_busy = false;
}

static std::atomic<bool> quit_requested{false};  // + and - held: the VBlank loop ends and the game closes
// Closing: _exit closes hid (libnx's __appExit) while the controllers' thread still reads it, and padUpdate then aborts in a closed
// shared memory: an Atmosphere fatal error at each close with + and - (2026-12-03). That thread stops first (hid_stop, hid_stopped).
static std::atomic<bool> hid_stop{false}, hid_stopped{false};

// ---------------------------------------------------------------- the overlay: an options menu (+ and -) and the frame rate
// Drawn into a 1280x720 picture of its own, a pixel r | g << 8 | b << 16 | a << 24 (alpha 0: the game shows through), in libnx's console
// font (16x16, a bit a pixel), and laid over the screens: by gl_backend.cpp's gl_present, or blended into the framebuffer by present_thread.
// The 3DS has no stick buttons, so L3 (the pointer) and R3 (the next layout) are free in every game.
extern "C" const u8 default_font_bin[];
static u32 overlay_px[1280 * 720];
static int ov_x0 = 1280, ov_y0 = 720, ov_x1 = 0, ov_y1 = 0;  // what of it isn't clear
static std::atomic<bool> overlay_dirty{true};
static std::mutex menu_m;
static bool menu_open;
static std::string g_game_folder;  // (its layouts.txt and pictures/)
static layout_editor::Editor &editor() {  // (menu_m)
    static layout_editor::Editor &e = *new layout_editor::Editor();
    return e;
}
static int menu_sel;
static std::atomic<u32> fps_shown{0};  // pictures of the top screen a second: the game's, and with cfg.fps60 the ones made in between
static std::atomic<u32> fps_game{0};   // the game's own
static u32 top_pictures;               // different pictures of the top screen shown, with cfg.fps60 (gl_present_now)

static void ov_rect(int x, int y, int w, int h, u32 c) {
    for (int j = std::max(0, y); j < std::min(720, y + h); j++)
        for (int i = std::max(0, x); i < std::min(1280, x + w); i++) overlay_px[j * 1280 + i] = c;
    ov_x0 = std::min(ov_x0, std::max(0, x)), ov_y0 = std::min(ov_y0, std::max(0, y));
    ov_x1 = std::max(ov_x1, std::min(1280, x + w)), ov_y1 = std::max(ov_y1, std::min(720, y + h));
}
static void ov_text(int x, int y, const char *s, u32 c) {
    // the text's box counts in what the next picture clears too (a line wider than the menu's panel left "close" on screen after it)
    const int n = (int)strlen(s);
    ov_x0 = std::min(ov_x0, std::max(0, x)), ov_y0 = std::min(ov_y0, std::max(0, y));
    ov_x1 = std::max(ov_x1, std::min(1280, x + 16 * n)), ov_y1 = std::max(ov_y1, std::min(720, y + 16));
    for (; *s; s++, x += 16) {
        const u16 *g = (const u16 *)default_font_bin + 16 * (u8)*s;
        for (int j = 0; j < 16; j++)
            for (int i = 0; i < 16; i++)
                if (g[j] & (0x8000 >> i) && x + i >= 0 && x + i < 1280 && y + j >= 0 && y + j < 720) overlay_px[(y + j) * 1280 + x + i] = c;
    }
}
static constexpr u32 OV_PANEL = 0xd8201810u, OV_TEXT = 0xffe8e8e8u, OV_DIM = 0xff909090u, OV_HI = 0xff40c8ffu, OV_BAR = 0xe0603020u;

static const char *k_language_names[] = {"Japanese", "English", "French", "German", "Italian", "Spanish", "Chinese (simplified)",
                                         "Korean", "Dutch", "Portuguese", "Russian", "Chinese (traditional)"};
// The menu is laid out as the options of the screen before the game are (ui_switch.h draws both): sections down the left, the chosen
// one's rows on the right, a few lines about the row. Every option is the game's own (launch_switch.cpp keeps them in
// sdmc:/3ds-nx/launch/<game>.txt).
enum MenuItem {
    M_RES_HANDHELD, M_RES_DOCKED, M_DYN_RES, M_OUTPUT, M_ASPECT, M_ASPECT_BOTTOM, M_FSR, M_FILTER, M_LAYOUT, M_EDIT, M_NEW_LAYOUT, M_FPS, M_SHADER_BAR, M_LANGUAGE, M_SHARE, M_RESTORE,
    M_EFFECTS, M_VSHADERS, M_PRECISE, M_LOGFRAME, M_SHADER_WAIT,
    M_LOG_LEVEL,  // the log: normal, detailed, crashes only (rt.h's rt_log_set_level)
    M_SHOW_RES, M_SHOW_STATS,  // readings under the frame rate while the game plays: the resolution; the clocks and their load
    M_LOCAL_PLAY,  // the 3DS's local wireless play: off, the console's local wireless, consoles on the same network (next start)
    M_LOADS,  // how long RomFS reads take: as on a 3DS, 2x, 4x, the fastest (fs.cpp)
    M_ONE_EYE,  // a game that draws the top screen for each eye draws it once
    M_SECOND_CORE,  // the 3DS's second core's threads run beside the first's, as on a 3DS (kernel.cpp)
    M_START_VIEW,  // what the screen before the game shows: the 3D banner, or the icon
    M_NEW_3DS,  // the game is told it runs on a New 3DS (next start)
    M_FPS60,  // in-between frames (gl_backend.cpp's fps60): a game at a steady 30 shown at 60; a 60 fps game's drops filled; 120
    M_CHEATS,  // every cheat, on or off
    M_SEARCH,  // the search of the game's memory, a view of its own in the Cheats section: the rows that follow
    M_S_TYPE, M_S_VALUE, M_S_FIRST, M_S_ANY, M_S_EQUAL, M_S_CHANGED, M_S_SAME, M_S_MORE, M_S_LESS, M_S_NEW,
    M_L3, M_R3, M_POINTER_STICK,  // Controls: each stick's click, and the pointer's stick
    M_LID, M_SLEEP_LID, M_BUTTONS_BACK,  // Controls: the 3DS's lid, and every button back to its own
    M_OVER_SIZE, M_OVER_OPACITY, M_OVER_CORNER,  // Screens: the Overlay layout's small screen, while that layout is the one shown
    M_COINS,  // General: the 3DS's Play Coins
    M_COUNT
};
constexpr int M_R3_BASE = 1000;     // M_R3_BASE + n: layout n, in or out of R3's turn (as many rows as the game has layouts)
constexpr int M_COMBO_BASE = 1100;  // + n: the combination of controls::Action n
constexpr int M_BUTTON_BASE = 1200; // + n: what gives the 3DS's button n
constexpr int M_CHEAT_BASE = 2000;  // + n: cheat n
constexpr int M_PLACE_BASE = 10000; // + n: place n of the ones the search found
#ifdef TORONJA_DESKTOP
enum MenuSection { S_GENERAL, S_GRAPHICS, S_SCREENS, S_CONTROLS, S_CHEATS, S_ADVANCED, S_COUNT, S_MULTIPLAYER = 100 };  // (no play with others there yet)
static const char *const k_section_names[S_COUNT] = {"General", "Graphics", "Screens", "Controls", "Cheats", "Advanced options"};
#else
enum MenuSection { S_GENERAL, S_GRAPHICS, S_SCREENS, S_CONTROLS, S_CHEATS, S_MULTIPLAYER, S_ADVANCED, S_COUNT };
static const char *const k_section_names[S_COUNT] = {"General", "Graphics", "Screens", "Controls", "Cheats", "Multiplayer", "Advanced options"};
#endif
enum { B_RESUME = S_COUNT, B_CLOSE, B_END };  // the two buttons under the sections
static int menu_section;                      // MenuSection, or a button
static bool menu_rows;                        // the rows have the cursor (menu_sel), else the sections
static bool close_asked;                      // "Close the game": A pressed once (A again closes)
static bool search_view;                      // the Cheats section shows the search
static cheats::Type search_t = cheats::T_U32;
static std::string search_text;               // the value as typed
static std::vector<u32> search_places;        // the first of the places found
static const char *search_note;               // what went wrong with the last of it, or null
static std::vector<int> section_items(int section) {
    switch (section) {
    case S_GENERAL: return {M_FPS, M_SHOW_RES, M_SHOW_STATS, M_LOADS, M_SHADER_BAR, M_LANGUAGE, M_COINS, M_RESTORE};
    case S_GRAPHICS: return {M_RES_HANDHELD, M_RES_DOCKED, M_DYN_RES, M_OUTPUT, M_ASPECT, M_ASPECT_BOTTOM, M_FSR, M_FILTER, M_FPS60};
    case S_SCREENS: {
        std::vector<int> v = {M_LAYOUT, M_EDIT, M_NEW_LAYOUT};
        if (layout_index == layouts::overlay_at()) v.insert(v.begin() + 1, {M_OVER_SIZE, M_OVER_OPACITY, M_OVER_CORNER});
        for (int i = 0; i < layouts::count() && i < 32; i++)
            if (!layouts::table()[(size_t)i].gone) v.push_back(M_R3_BASE + i);
        return v;
    }
    case S_CHEATS: {
        std::vector<int> v;
        if (search_view) {
            if (!cheats::searching()) return {M_S_TYPE, M_S_VALUE, M_S_FIRST, M_S_ANY};
            v = {M_S_VALUE, M_S_EQUAL, M_S_CHANGED, M_S_SAME, M_S_MORE, M_S_LESS, M_S_NEW};
            for (size_t i = 0; i < search_places.size(); i++) v.push_back(M_PLACE_BASE + (int)i);
            return v;
        }
        v = {M_CHEATS, M_SEARCH};
        for (int i = 0; i < cheats::count(); i++) v.push_back(M_CHEAT_BASE + i);
        return v;
    }
    case S_CONTROLS: {
        std::vector<int> v = {M_L3, M_R3, M_POINTER_STICK, M_LID, M_SLEEP_LID};
        for (int i = 0; i < controls::ACTIONS; i++) v.push_back(M_COMBO_BASE + i);
        for (int i = 0; i < controls::GAME_BUTTONS; i++) v.push_back(M_BUTTON_BASE + i);
        v.push_back(M_BUTTONS_BACK);
        return v;
    }
    case S_MULTIPLAYER: return {M_SHARE, M_LOCAL_PLAY};
    case S_ADVANCED:
        return {M_SECOND_CORE, M_ONE_EYE, M_EFFECTS, M_VSHADERS, M_PRECISE, M_SHADER_WAIT, M_LOG_LEVEL, M_LOGFRAME,
                M_START_VIEW, M_NEW_3DS};
    }
    return {};
}
static std::vector<int> menu_items(int section) {
    std::vector<int> v = section_items(section);
    if (k_desktop) std::erase_if(v, [](int i) { return i == M_RES_HANDHELD || i == M_SHOW_STATS || i == M_SLEEP_LID; });
    return v;
}
static int share_mode;    // share::OFF, NETWORK or WIRELESS (the menu's; off at every start)
static bool new_3ds_started;  // what the game was told at its start (the menu's choice is the next start's)
static int local_play_started = 1;  // the local play the game started with (the menu's choice is the next start's)
namespace localplay { void set_mode(int mode); }  // localplay_switch.cpp
static bool frame_asked;  // Advanced's "Log one frame": asked for, until the menu closes
static bool restore_asked, restored;  // "Restore default options": A pressed once (A again restores); restored since the menu opened
static unsigned r3_layouts = 15;      // the layouts R3 goes through, a bit each (the game's own)
static bool second_core_game = true;  // the 3DS's second core beside the first: the game's own choice (its render.txt), on if it has none
static bool second_core_on() { return cfg.second_core < 0 ? second_core_game : cfg.second_core != 0; }
static int precise_choice = -1;       // exact vertex depth: -1 the game's own choice, 0 off, 1 on (from the next start)
static int precise_game = 1, precise_now = 1;  // the game's own choice (its render.txt), and the one this session runs with
static std::atomic<int> combo_asked{-1};  // the controls::Action whose combination is being pressed for the menu (-1 none)
static const char *combo_note;            // why the last one wasn't taken, or null (menu_m)
static int coins = -1, coins_file = -1;   // the Play Coins as the menu has them, and as the file does (menu_m; written when it closes)
static std::atomic<int> quit_left{0};  // + and - held: seconds left before the game closes (0: not shown)

// ---------------------------------------------------------------- the recommended clocks
// The clocks recommended for this game (the user, 2026-12-08: the recommended ones said, per game; 2026-12-09: said in a line at the
// top while the menu is open, for the player to set with a clock tool, as nothing here sets one). From what was
// measured while it played, in this session and the ones before (gl_backend.cpp's 3 s windows, kept in
// sdmc:/3ds-nx/launch/<game>.measured.txt): a CPU at 1785 MHz where the game's own code or our GPU thread held it under its pace, a GPU
// at 460 MHz and memory at 1600 handheld where the GPU did, in 1% of the windows or more and 3 at least; the system's otherwise. Never
// past the official maximums: those are the player's to choose. A game's render.txt can say its own (clock_cpu = 1785, ...; 0 the
// system's), which come first. Docked, the GPU's official maximum is the system's own clock (768 MHz), so nothing past it is said.
namespace gpu { void gl_limit_windows(u32 out[6]); }
static u32 measured_base[6];          // the sessions before this one: windows handheld, docked; GPU slow handheld, docked; game code, GPU thread
static int rec_game[clocks::COUNT] = {-1, -1, -1, -1};  // render.txt's, -1 none
static std::string measured_path() { return std::string(CARD "/3ds-nx/launch/") + game_name() + ".measured.txt"; }
static void measured_load() {
    if (FILE *f = fopen(measured_path().c_str(), "r")) {
        unsigned v[6];
        char line[160];
        while (fgets(line, sizeof line, f))
            if (sscanf(line, " windows = %u %u %u %u %u %u", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) == 6)
                for (int i = 0; i < 6; i++) measured_base[i] = v[i];
        fclose(f);
    }
}
static void measured_all(u32 out[6]) {
    u32 now[6];
    gpu::gl_limit_windows(now);
    for (int i = 0; i < 6; i++) out[i] = measured_base[i] + now[i];
}
static void measured_save() {
    u32 v[6];
    measured_all(v);
    if (!v[0] && !v[1]) return;
    if (FILE *f = fopen(measured_path().c_str(), "w")) {
        fprintf(f, "# 3 s windows this game played (the in-game menu's recommended clocks): handheld, docked; the GPU the limit handheld,\n"
                   "# docked; the game's own code the limit; our GPU thread the limit\nwindows = %u %u %u %u %u %u\n",
                v[0], v[1], v[2], v[3], v[4], v[5]);
        fclose(f);
    }
}
// the recommended MHz per domain (0: the system's); *minutes: how long was measured
static void recommended(int rec[clocks::COUNT], u32 *minutes) {
    u32 w[6];
    measured_all(w);
    *minutes = (w[0] + w[1]) * 3 / 60;
    auto often = [](u32 n, u32 of) { return n >= 3 && n * 100 >= of; };
    const bool cpu = often(w[4] + w[5], w[0] + w[1]), gpu_hh = often(w[2], w[0]);
    rec[clocks::CPU] = cpu ? 1785 : 0;
    rec[clocks::GPU_HANDHELD] = gpu_hh ? 460 : 0;
    rec[clocks::GPU_DOCKED] = 0;
    rec[clocks::MEM] = gpu_hh ? 1600 : 0;
    for (int d = 0; d < clocks::COUNT; d++)
        if (rec_game[d] >= 0) rec[d] = rec_game[d];
}

static int precise_wanted() { return precise_choice < 0 ? precise_game : precise_choice; }
static std::string menu_value(int item) {
    if (item >= M_PLACE_BASE) {
        const size_t i = (size_t)(item - M_PLACE_BASE);
        if (i >= search_places.size()) return "";
        const cheats::Type t = cheats::search_type();
        return (cheats::held(search_places[i]) ? "held  " : "") + cheats::show(t, cheats::read(t, search_places[i]));
    }
    if (item >= M_CHEAT_BASE) return cheats::on(item - M_CHEAT_BASE) ? "On" : "Off";
    if (item >= M_BUTTON_BASE) return std::string("< ") + controls::button_name(cfg.buttons.from[item - M_BUTTON_BASE]) + " >";
    if (item >= M_COMBO_BASE) {
        if (combo_asked == item - M_COMBO_BASE) return "press it now...";
        const unsigned held = cfg.combos.held[item - M_COMBO_BASE];
        return held ? controls::combo_name(held) : "None: press A";
    }
    if (item >= M_R3_BASE) return r3_layouts >> (item - M_R3_BASE) & 1 ? "On" : "Off";
    char b[64];
    switch (item) {
    case M_RES_HANDHELD:
    case M_RES_DOCKED: {  // (what holds the game under its pace, and what to do about it, is above the rows: menu_advice)
        const int s = item == M_RES_HANDHELD ? cfg.res_handheld : cfg.res_docked;
        snprintf(b, sizeof b, "%dx (%dx%d)", s, 400 * s, 240 * s);
        return b;
    }
    case M_LOG_LEVEL: {
        static const char *const k[] = {"Crashes only", "Normal", "Detailed (bug report)"};
        return k[std::clamp(cfg.log_level, 0, 2)];
    }
    case M_SHOW_RES: return cfg.show_res ? "On" : "Off";
    case M_LOCAL_PLAY: {
        static const char *const k[] = {"Off (next start)", "Local wireless (next start)", "Local network (next start)"};
        static const char *const now[] = {"Off", "Local wireless (LDN)", "Local network"};
        return cfg.local_play == local_play_started ? now[std::clamp(cfg.local_play, 0, 2)] : k[std::clamp(cfg.local_play, 0, 2)];
    }
    case M_SHOW_STATS: return cfg.show_stats ? "On" : "Off";
    case M_ONE_EYE: return cfg.one_eye ? "On" : "Off";
    case M_SECOND_CORE: return second_core_on() ? "On" : "Off";
    case M_LOADS: {
        static const char *k[] = {"As on a 3DS", "2x", "4x", "Fastest"};
        return k[cfg.fast_loads & 3];
    }
    case M_START_VIEW: return cfg.start_view ? "Game icon" : "3D banner";
    case M_NEW_3DS: return cfg.new_3ds == new_3ds_started ? (cfg.new_3ds ? "On" : "Off") : (cfg.new_3ds ? "On (next start)" : "Off (next start)");
    case M_FPS: return cfg.show_fps ? "On" : "Off";
    case M_FPS60: return launch::fps60_name(cfg.fps60);
    case M_EDIT: case M_NEW_LAYOUT: return "";
    case M_LAYOUT: return layouts::at(layout_index).name.c_str();
    case M_EFFECTS: return cfg.gpu_effects ? "On" : "Off (slower, exact)";
    case M_VSHADERS: return cfg.gpu_vs ? (k_desktop ? "GPU (pauses at new scenes)" : "GPU") : k_desktop ? "CPU" : "CPU (slower)";
    case M_PRECISE: {
        std::string s = precise_choice < 0 ? std::string("Game's choice (") + (precise_game ? "On" : "Off") + ")"
                                           : precise_choice ? "On" : "Off";
        if ((precise_wanted() != 0) != (precise_now != 0)) s += ", at next start";
        return s;
    }
    case M_SHADER_BAR: return cfg.shader_bar ? "On" : "Off";
    case M_SHADER_WAIT: {  // (shader_wait: holds from the next draw; a test, with glitches while shaders are made)
        static const char *k[] = {"Default", "1: skip the draw", "2: general shader or skip", "3: general or similar shader", "4: wait %d ms, then 3"};
        snprintf(b, sizeof b, k[cfg.shader_wait], cfg.shader_wait_ms);
        return b;
    }
    case M_CHEATS: return cheats::enabled() ? "On" : "Off";
    case M_SEARCH: return cheats::searching() ? "Go on  >" : ">";
    case M_S_TYPE: {
        static const char *const k[cheats::T_COUNT] = {"0 to 255 (1 byte)", "0 to 65535 (2 bytes)", "Larger (4 bytes)", "With decimals"};
        return std::string("< ") + k[search_t] + " >";
    }
    case M_S_VALUE: return search_text.empty() ? "press A to type it" : search_text;
    case M_S_FIRST: case M_S_ANY: case M_S_EQUAL: case M_S_CHANGED: case M_S_SAME: case M_S_MORE: case M_S_LESS: case M_S_NEW: return "press A";
    case M_DYN_RES: return std::string("< ") + launch::dyn_res_name(cfg.dyn_res) + " >";
    case M_ASPECT: return layouts::game_wide() ? aspect::k_3ds_patched : std::string("< ") + aspect::k_3ds_names[cfg.aspect] + " >";
    case M_ASPECT_BOTTOM: return std::string("< ") + aspect::k_3ds_bottom_names[cfg.aspect_bottom] + " >";
    case M_OUTPUT: return std::string("< ") + output::name(cfg.output) + " >";
    case M_FILTER: return "< " + filters::list()[(size_t)filters::named(cfg.filter)].name + " >";
    case M_FSR: return std::string("< ") + launch::fsr_name(cfg.fsr) + " >";
    case M_RESTORE: return restore_asked ? "press A again" : restored ? "done" : "press A";
    case M_L3: case M_R3: {
        const int b = item == M_L3 ? controls::L3 : controls::R3;
        for (int i = 0; i < controls::GAME_BUTTONS; i++)
            if (cfg.buttons.from[i] == b) return std::string("The game's ") + controls::game_button_name(i);
        static const char *const k[6] = {"Nothing", "Bottom screen pointer", "Next screen layout", "This menu", "Swap the screens", "The 3DS's lid"};
        return k[std::clamp(item == M_L3 ? cfg.l3_action : cfg.r3_action, 0, 5)];
    }
    case M_LID: return kernel::lid_closed() ? "Closed" : "Open";
    case M_SLEEP_LID: return cfg.sleep_lid ? "On" : "Off";
    case M_BUTTONS_BACK: return cfg.buttons.changed() ? "press A" : "they are";
    case M_OVER_SIZE: case M_OVER_OPACITY:
        snprintf(b, sizeof b, "< %d%% >", item == M_OVER_SIZE ? cfg.overlay.size : cfg.overlay.opacity);
        return b;
    case M_OVER_CORNER: {
        static const char *const k[4] = {"Bottom right", "Bottom left", "Top left", "Top right"};
        return k[cfg.overlay.corner & 3];
    }
    case M_COINS: return coins < 0 ? "" : "< " + std::to_string(coins) + " >";
    case M_POINTER_STICK: return cfg.pointer_stick ? "Left stick" : "Right stick";
    case M_LOGFRAME: return frame_asked ? "asked" : "press A";
    case M_SHARE: {
        static const char *k_mode[] = {"Off", "Wi-Fi network", "Local wireless"};
        static const char *k_state[] = {"", " (waiting)", " (connected)", " (couldn't start)"};
        return std::string(k_mode[share_mode]) + (share_mode ? k_state[share::state() & 3] : "");
    }
    case M_LANGUAGE: {
        const int l = g_settings.language;
        const int told = kernel::pick_language(kernel::cfg_languages(), l, kernel::g_system_language);
        std::string s = l < 0 || l > 11 ? std::string(k_desktop ? "This PC's (" : "Console's (") + k_language_names[told] + ")" : k_language_names[l];
        if (told != kernel::cfg_language()) s += " (at next start)";
        return s;
    }
    default: return "";
    }
}
static std::string menu_label(int item) {
    static const char *const k[] = {
        "Resolution (handheld)", k_desktop ? "Resolution" : "Resolution (docked)", "Dynamic resolution", k_desktop ? "Picture" : "Picture to the TV", aspect::k_row_top, aspect::k_row_bottom, "FSR 1 upscaling", "Picture filter", "Screen layout", "Edit this layout", "Make a new layout", "Show FPS", "Shader compile bar", "Game language",
        "Share screens", "Restore default options", "GPU effects", "Vertex shaders", "Exact vertex depth", "Log one frame (bug report)",
        "Shader compile", "Log", "Show resolution", "Show clocks and load", "Local play", "Loads", "One eye (3D games)", "Second core",
        "Start screen shows", "New 3DS (C-stick)", "Frames in between", "Cheats", "Search the memory", "Kind of number", "Value",
        "Search: equal to the value", "Search: value not known", "Keep: equal to the value", "Keep: it changed", "Keep: it didn't change",
        "Keep: it went up", "Keep: it went down", "New search", "Left stick click", "Right stick click", "Pointer moved with",
        "The 3DS's lid", "Console's sleep closes it", "Every button back to its own", "Small screen's size", "Small screen's opacity", "Small screen's corner", "Play Coins"};
    static_assert(sizeof k / sizeof *k == M_COUNT, "a name for each row");
    if (item >= M_PLACE_BASE) {
        char b[16];
        const size_t i = (size_t)(item - M_PLACE_BASE);
        snprintf(b, sizeof b, "%08X", i < search_places.size() ? search_places[i] : 0u);
        return b;
    }
    if (item >= M_CHEAT_BASE) return ui::plain_name(cheats::name(item - M_CHEAT_BASE), 60);
    if (item >= M_BUTTON_BASE) return std::string("The 3DS's ") + controls::game_button_name(item - M_BUTTON_BASE);
    if (item >= M_COMBO_BASE) {
        static const char *const k[controls::ACTIONS] = {"Combo: next layout", "Combo: swap screens", "Combo: 3DS lid", "Combo: pointer", "Combo: this menu"};
        return k[item - M_COMBO_BASE];
    }
    if (item >= M_R3_BASE) return "Show: " + layouts::at(item - M_R3_BASE).name;
    return k[item];
}
// what a row is for, under the rows
static std::string menu_about(int item) {
    if (item >= M_PLACE_BASE) return "A  Write another value    X  Hold it at this one    Y  Keep it as a cheat";
    if (item >= M_CHEAT_BASE) {
        const char *p = cheats::problem(item - M_CHEAT_BASE);
        return p ? p : "Done at every frame while it is on. Turned off, the game keeps what it had last written.";
    }
    if (item >= M_BUTTON_BASE)
        return "The button of this console that is that one for the game. Giving it one that another has makes the two change places. The "
               "menus keep the usual ones.";
    if (item >= M_COMBO_BASE) {
        if (combo_note) return combo_note;
        return "A: press the new one, a button or several held together (a stick's click too). X: none. The game no longer gets a button "
               "that is alone here.";
    }
    if (item >= M_R3_BASE) return "Off: this game leaves that layout out, here and when " NEXT_LAYOUT_KEY " goes to the next one. The other games keep it.";
    switch (item) {
    case M_RES_HANDHELD: return "How many times the 3DS's 400x240 the game is drawn at with the console in your hands.";
    case M_RES_DOCKED: return k_desktop ? "How many times the 3DS's 400x240 the game is drawn at." : "How many times the 3DS's 400x240 the game is drawn at with the console in its dock.";
    case M_DYN_RES: return launch::dyn_res_about(cfg.dyn_res);
    case M_ASPECT: return layouts::game_wide() ? "Its code is changed for 16:9 already: a patch, or a mod." : aspect::about_3ds(cfg.aspect);
    case M_ASPECT_BOTTOM: return aspect::about_3ds_bottom(cfg.aspect_bottom);
    case M_OUTPUT: return launch::output_about(cfg.output);
    case M_FILTER: {
        static std::string s;
        return (s = gpu::gl_filter_refused() ? "This filter can't be used: its text doesn't compile." : launch::filter_about(cfg.filter)).c_str();
    }
    case M_FSR: return launch::fsr_about(cfg.fsr);
    case M_FPS60: return launch::fps60_about(cfg.fps60);
    case M_LAYOUT: return "Where the 3DS's two screens go on this one, and " NEXT_LAYOUT_KEY " goes to the next one. The rows below say which this game has.";
    case M_EDIT: return "The screens are moved, enlarged and turned over the running game, with a picture of your own around them if you like. One of the program's own is copied first.";
    case M_NEW_LAYOUT: return "A layout of your own, beginning as this one. It is kept for every game, or only for this one.";
    case M_FPS: return "The frame rate, in a corner while the game plays.";
    case M_SHADER_BAR: return "A bar at the bottom while shaders are made during the game, which is what a stutter then is.";
    case M_LANGUAGE: return "The language the game is told the console is set to, from its next start. English where it doesn't have the console's.";
    case M_SHARE: return "Shows the game on another console that runs Toronja Link, which can play on it too.";
    case M_LOCAL_PLAY:
        return "The 3DS's local play with other consoles, which must have the same chosen here. Local wireless: from console to console, both "
               "with this program opened over the same game. Local network: consoles on the same Wi-Fi or cable. From the game's next start.";
    case M_RESTORE: return "Puts every option of this game back as it was. Saves and cheats are not touched.";
    case M_L3: case M_R3:
        return "What a click of this stick does while playing: the pointer for the bottom screen on and off, the next screen layout, "
               "this menu, the two screens in each other's place, the 3DS's lid closed or opened, or nothing.";
    case M_LID:
        return "For a game that asks for the 3DS to be closed. Most sleep while it is, as on a 3DS: open it again to go on. It can be given "
               "to a stick's click or to buttons held together too.";
    case M_SLEEP_LID:
        return "Putting this console to sleep counts as closing the 3DS, and waking it as opening it. The game sees both when it goes on, "
               "a second apart. The HOME menu doesn't count.";
    case M_BUTTONS_BACK: return "Each of the 3DS's buttons on the one of the same name here; + is Start and - is Select.";
    case M_OVER_SIZE: case M_OVER_OPACITY: case M_OVER_CORNER: return "The small screen of the Overlay layout. Touch works on it however faint it is.";
    case M_COINS:
        return "The 3DS's Play Coins, 300 at most: the same ones for every game. The change is kept when this menu closes; a game that is "
               "already showing them may need to look again.";
    case M_POINTER_STICK:
        return "The stick that moves the pointer while it is on; ZR touches where it points. That stick doesn't reach the game meanwhile: "
               "the right one leaves the Circle Pad free.";
    case M_EFFECTS: return "Copies of the picture into textures are made on the GPU. Off: through memory, exact and slower.";
    case M_VSHADERS: return k_desktop ? "Where the game's vertex programs run. On the GPU the driver makes their code again for each kind of draw, and the game stops "
                                        "meanwhile. Frames in between always use the GPU." : "The game's vertex programs on the GPU. On the CPU: slower, for a game whose models look wrong.";
    case M_PRECISE: return "For surfaces that flicker over each other, or a seam between them. From the game's next start.";
    case M_LOGFRAME: return "Writes every draw of the next frame to the game's log, once this menu closes. For a bug report.";
    case M_SHADER_WAIT: return "What is drawn while a shader is made, for this session only. Anything but Default may show glitches meanwhile.";
    case M_LOG_LEVEL: return "How much goes to the game's log. Detailed is for a bug report; it can slow the game down.";
    case M_SHOW_RES: return "The resolution the game is drawn at, under the frame rate.";
    case M_SHOW_STATS: return "The CPU's, the GPU's and the memory's clocks, and how busy each is, under the frame rate.";
    case M_LOADS:
        return "How long the game's loads take. As on a 3DS is how the game was made for. A game that loads in the background while it plays "
               "may misbehave with the faster ones: go back then.";
    case M_ONE_EYE:
        return "A game that draws the top screen once for each eye draws it once: the same picture, faster. Turn it off if the top screen "
               "looks wrong.";
    case M_SECOND_CORE:
        return "The game's work for the 3DS's second core is done alongside the rest, as on a 3DS, instead of waiting its turn: without it, "
               "objects can vanish for a moment when the area changes. If a game runs worse or stops with it, turn it off.";
    case M_START_VIEW: return "What the screen before the game shows: the game's 3D banner, moving, or its icon.";
    case M_NEW_3DS: return "The game is told the console is a New 3DS: for a game that reads the second stick only there. From its next start.";
    case M_CHEATS:
        return cheats::count() ? "All of them at once; each keeps its own choice below."
                               : "No cheats for this game. They go in sdmc:/3ds-nx/cheats/<title id>.txt, as for Citra: [name], then its lines.";
    case M_SEARCH:
        return "Finds where the game keeps a number (lives, coins): search for the one you see, play until it changes, and keep the places "
               "that changed with it.";
    case M_S_TYPE: return "Most counters are 1 or 2 bytes; money and points, 4. Positions and health bars often have decimals.";
    case M_S_VALUE: return "The number as the game shows it. 0x before it: hexadecimal.";
    case M_S_FIRST: return "Every place of the game's memory that holds the value now.";
    case M_S_ANY: return "Starts from every place: for a bar or anything else without a number. Then keep what went up, went down or changed.";
    case M_S_EQUAL: case M_S_CHANGED: case M_S_SAME: case M_S_MORE: case M_S_LESS:
        return "Only the places found so far that fit, against what they held at the last search. The rest are left out.";
    case M_S_NEW: return "Forgets the places found and starts again.";
    }
    return "";
}

// What holds the game under its pace, and what to do about it: lines above the main view's rows, only while a verdict of
// gl_backend.cpp's stands (gl_gpu_limited, gl_cpu_limited: measured over the 6 s before the menu was opened, kept while it is open).
// The user asked for a warning with the real options and one recommended, not a change behind their back (2026-12-08). The first
// line says what is the limit and the frame rate measured (frames per 100 VBlanks, as frames a second), the second the clocks really
// running (console_clocks, the watchdog's clocks line), then the options, the recommended one first, chosen by rule:
// - The GPU. Handheld, under 460 MHz: the GPU at 460 with a clock tool first, as it costs no picture (measured: one game at 3x,
//   65% of the time waiting in the swap at 307 MHz); then the resolution a step down. In every other case the resolution a step
//   down first, then a clock tool past the maximum. 460.8 MHz handheld and 768 MHz docked are the console's own
//   maximums (its performance configurations); nothing changes a clock unless the player chooses it there, and
//   anything past those is said to be at their own risk, with no value named: none was measured here.
// - The game's own code. The resolution does not help and no row of the menu takes work off the game's core (vertex programs on
//   the CPU, frame copies through memory and shader compiles are all the GPU thread's): a CPU overclock, up to 1785 MHz, the
//   console's own maximum (what its loading mode runs at), is the one option.
// - Our GPU thread. The rows that really load it, when they are off their defaults: Advanced's vertex shaders on the CPU and GPU
//   effects off (both run on that thread); then the CPU overclock. Design choice, not yet measured on the console: how much each gives.
// On the Switch 2 the clocks and sysmodules above don't apply: the resolution and the menu's own rows only.
// The lines fit the panel: 52 characters.
static std::vector<std::string> menu_advice() {
    std::vector<std::string> a;
    u32 pct = 0, per100 = 0, busy = 0;
    const bool gpu_lim = gpu::gl_gpu_limited(&pct, &per100);
    const int cpu_lim = gpu_lim ? 0 : gpu::gl_cpu_limited(&busy, &per100);
    if (!gpu_lim && !cpu_lim) return a;
    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    const int s = docked ? cfg.res_docked : cfg.res_handheld;
    const u32 fps = per100 * 60 / 100;
    char b[96];
    int n = 0;
    bool rec_given = false;
    // an option, of one or two lines; the first that may be recommended is
    auto opt = [&](const std::string &l1, const char *l2 = nullptr, bool may_rec = true) {
        const bool rec = may_rec && !rec_given;
        rec_given |= rec;
        a.push_back("  " + std::to_string(++n) + ". " + l1 + (rec && !l2 ? " (recommended)" : ""));
        if (l2) a.push_back(std::string("     ") + l2 + (rec ? " (recommended)" : ""));
    };
    auto res_step = [&] {
        snprintf(b, sizeof b, "Resolution %dx -> %dx", s, s - 1);
        if (s > 1) opt(b);
    };
#ifndef __SWITCH2__
    u32 hz[3];
    console_clocks(hz);
    const u32 cpu_mhz = hz[0] / 1000000, gpu_mhz = hz[1] / 1000000;
    auto cpu_overclock = [&] {
        if (!cpu_mhz || cpu_mhz < 1780) opt("A clock tool (sys-clk): CPU 1785 MHz,", "the official maximum");
    };
#endif
    if (gpu_lim) {
        snprintf(b, sizeof b, "! The GPU is the limit here (about %u fps).", fps);
        a.push_back(b);
#ifdef __SWITCH2__
        res_step();
#else
        if (gpu_mhz) {
            snprintf(b, sizeof b, "  GPU %u MHz, CPU %u MHz, %s.", gpu_mhz, cpu_mhz, docked ? "docked" : "handheld");
            a.push_back(b);
        }
        if (docked) {
            res_step();
            if (gpu_mhz && gpu_mhz < 760) opt("A clock tool (sys-clk): GPU docked 768 MHz", "(it runs under that now)");
            else opt("A clock tool: GPU docked past 768 MHz,", "the official maximum: at your own risk", false);
        } else if (gpu_mhz && gpu_mhz < 455) {
            opt("A clock tool (sys-clk): GPU handheld 460", "MHz, the official maximum");
            res_step();
        } else {
            res_step();
            opt("A clock tool: GPU handheld past 460 MHz,", "the official maximum: at your own risk", false);
        }
#endif
        if (!cfg.dyn_res && s > 1) opt("Dynamic resolution, in this menu", nullptr, false);
        if (s <= 1) a.push_back("  The resolution is already 1x.");
    } else if (cpu_lim == 1) {
        a.push_back("! The game's own code is the limit here:");
        snprintf(b, sizeof b, "  its CPU core %u%% busy, about %u fps.", busy, fps);
        a.push_back(b);
#ifdef __SWITCH2__
        a.push_back("  A lower resolution won't help.");
#else
        if (cpu_mhz) snprintf(b, sizeof b, "  CPU %u MHz. A lower resolution won't help.", cpu_mhz);
        else snprintf(b, sizeof b, "  A lower resolution won't help.");
        a.push_back(b);
        cpu_overclock();
        if (!n) a.push_back("  The CPU is at its official maximum already.");
#endif
        a.push_back("  No menu option takes work off that core.");
    } else {
        a.push_back("! Our render thread is the limit here:");
#ifdef __SWITCH2__
        snprintf(b, sizeof b, "  %u%% busy, about %u fps.", busy, fps);
#else
        if (cpu_mhz) snprintf(b, sizeof b, "  %u%% busy, about %u fps. CPU %u MHz.", busy, fps, cpu_mhz);
        else snprintf(b, sizeof b, "  %u%% busy, about %u fps.", busy, fps);
#endif
        a.push_back(b);
        if (!cfg.gpu_vs) opt("Advanced > Vertex shaders: GPU");
        if (!cfg.gpu_effects) opt("Advanced > GPU effects: On");
#ifndef __SWITCH2__
        cpu_overclock();
#endif
        if (!n) a.push_back("  No option here lightens that thread.");
    }
    return a;
}
static std::atomic<bool> advice_shown{false};  // the menu shows advice now: redrawn once a second, as the clocks it quotes may change
static std::string advice_logged;              // the advice last written to the log (menu_m held); empty again when the menu closes

// The shaders made while the game plays (cfg.shader_bar): a bar at the bottom while they are, which is what a stutter then is. deko3d's
// compile thread has a queue (made of made plus waiting since this burst began); OpenGL makes each on the spot, so its bar shows the
// count made in this burst and stays a moment after the last. overlay_tick keeps these; the preload's own count (top right) comes first.
static u32 bar_made, bar_total;   // in this burst: made, and made plus waiting (0: none waiting, a count only)
static bool bar_shown;
// Advanced > Show clocks and load (the user, 2026-12-09: the speeds the game runs at, CPU, GPU and memory, and how much of each is in
// use; small, yet readable). Read once a second by overlay_tick:
// - the clocks, as clocks_switch.cpp reads them (0 where the console doesn't say: the line then has no MHz);
// - the CPU's load: the busier of the game's own threads and our GPU thread, each on a core of its own (what holds a game back is
//   one core, not their mean);
// - the GPU's: the driver's own figure, tenths of a percent (nvhost-ctrl-gpu's PMU load, what Status Monitor reads). Switch 1 only;
// - the memory's: what the program has in use of what it was given, where the system's count tells (see below).
extern "C" char *fake_heap_start, *fake_heap_end;  // (libnx: the heap malloc is given)
static std::atomic<u32> stat_hz[3], stat_cpu{0}, stat_gpu{~0u}, stat_mem{0};  // (stat_gpu ~0: not known)
static std::atomic<u32> stats_slowest_us{0};  // (for the log)
static void stats_update() {
    static u64 t_last, busy_last;
    static u32 s_last, b_last;
    const u64 now = armTicksToNs(armGetSystemTick()), busy = gpu_busy_ns.load();
    const u32 sm = guest_samples.load(), bs = guest_busy_samples.load();
    const u64 wall = now - t_last;
    const u32 render = t_last && wall ? (u32)((busy - busy_last) * 100 / wall) : 0;
    const u32 guest = sm != s_last ? (bs - b_last) * 100 / (sm - s_last) : 0;
    t_last = now, busy_last = busy, s_last = sm, b_last = bs;
    stat_cpu = std::min<u32>(100, std::max(render, guest));
    u32 hz[3] = {};
    clocks::read(hz);
    for (int i = 0; i < 3; i++) stat_hz[i] = hz[i];
    // (The system's count of what the program uses has the whole heap in it, taken at the start: 99% always. So that count less the
    // heap, plus the part of the heap malloc has handed out.)
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const u64 heap = (u64)(fake_heap_end - fake_heap_start), arena = heap_given(fake_heap_start);
    if (used >= heap && arena <= heap) used = used - heap + arena;
    // (97% and up: the program holds all its memory from the start, as on the Switch 2, where malloc has no heap of libnx's to
    // subtract; that says nothing of what is in use, so no figure is shown)
    const u32 mem = total ? (u32)(used * 100 / total) : ~0u;
    stat_mem = mem >= 97 ? ~0u : mem;
#ifndef __SWITCH2__
    static int state;  // 0 not tried, 1 open, 2 refused
    static u32 fd;
    if (!state) state = R_SUCCEEDED(nvOpen(&fd, "/dev/nvhost-ctrl-gpu")) ? 1 : 2;
    u32 load = 0;
    stat_gpu = state == 1 && R_SUCCEEDED(nvIoctl(fd, 0x80044715, &load)) ? std::min<u32>(100, load / 10) : ~0u;
#endif
    const u32 us = (u32)((armTicksToNs(armGetSystemTick()) - now) / 1000);
    if (us > stats_slowest_us) stats_slowest_us = us;
}
// On a thread of its own: the clocks and the GPU's load are the system's to tell, and the thread that draws doesn't wait for its answers
static void stats_thread() {
    for (;; svcSleepThread(1000000000))
        if (cfg.show_stats) stats_update();
}

// the menu as it is now, for ui::draw and ui::hit (menu_m held)
static ui::Screen menu_screen() {
    ui::Screen s;
    s.title = ui::plain_name(g_game.name, 35);
    char corner[48];
    if (fps_shown != fps_game) snprintf(corner, sizeof corner, "%u FPS (game %u)   Toronja Loader", fps_shown.load(), fps_game.load());
    else snprintf(corner, sizeof corner, "%u FPS   Toronja Loader", fps_shown.load());
    s.corner = corner;
    for (const char *n : k_section_names) s.sections.push_back(n);
    s.buttons = {"Back to the game", close_asked ? "A again: close" : "Close the game"};
    s.section = menu_section, s.item = menu_sel, s.in_rows = menu_rows;
    s.bg = (ui::S_BG & 0xffffff) | 0xf4000000u;  // (the game shows through, a little)
    s.help = !menu_rows ? "A  OK      B  Back to the game" : "Left/Right  Change      B  Back";
    if (menu_section >= S_COUNT) {
        s.about.push_back({menu_section == B_CLOSE ? "Closes the game. What you haven't saved in the game is lost."
                                                   : k_desktop ? "Escape does the same." : "+ and - together, or B, do the same."});
        return s;
    }
    const std::vector<int> items = menu_items(menu_section);
    for (int it : items) {
        ui::Row r;
        r.label = menu_label(it), r.value = menu_value(it);
        if (it >= M_CHEAT_BASE && it < M_PLACE_BASE) r.dim = !cheats::enabled() || cheats::problem(it - M_CHEAT_BASE);
        s.rows.push_back(r);
    }
    const int shown = items[(size_t)(menu_rows ? std::clamp(menu_sel, 0, (int)items.size() - 1) : 0)];
    if (menu_section == S_CHEATS && search_view) {
        if (search_note) s.about.push_back({search_note, ui::S_WARN});
        else if (cheats::searching()) {
            char b[64];
            const unsigned long long n = cheats::found();
            snprintf(b, sizeof b, n > search_places.size() ? "%llu places found, the first %zu shown." : "%llu places found.", n, search_places.size());
            s.about.push_back({b, ui::S_TEXT});
        }
    }
    s.about.push_back({menu_about(shown)});
    if (shown == M_FPS60) s.about.push_back({launch::k_fps60_warning, ui::S_WARN});
    if (shown == M_FILTER && !cfg.filter.empty() && !gpu::gl_filter_refused()) {
        if (const std::string w = launch::filter_warning(cfg.filter); !w.empty()) s.about.push_back({w, ui::S_WARN});
        u32 shown_us, all_us;
        gpu::gl_measured(&shown_us, &all_us);
        bool near_limit;
        if (const std::string t = filters::measured((float)shown_us / 1000, (float)all_us / 1000, near_limit); !t.empty()) s.about.push_back({t, near_limit ? ui::S_WARN : ui::S_TEXT});
    }
    if (shown == M_LAYOUT || (shown >= M_R3_BASE && shown < M_R3_BASE + layouts::count()))
        if (const char *w = layouts::warning(layouts::at(shown == M_LAYOUT ? layout_index.load() : shown - M_R3_BASE))) s.about.push_back({w, ui::S_WARN});
    return s;
}

// ---- two notes over the game: the layout R3 changed to, and how to open the menu
// The layout's name in the top right corner for 2.5 s after R3 (the next one replaces it at once), or that local play begins.
static std::atomic<int> toast_layout{-1};
static std::string toast_note;  // (menu_m) other words in its place, for toast_layout -2: what the layouts' editor did
static std::atomic<u64> toast_until{0};
// "Press + and - together for the menu" along the bottom for the game's first 7.5 s, over a shade that fades upwards; it then slides
// down and out, at once if the two are pressed meanwhile. The buttons as their signs in a disc, not as words.
constexpr u64 k_hint_frames = 450, k_hint_slide = 18;
static std::atomic<u64> hint_end{k_hint_frames};
static void ov_bounds(int x, int y, int w, int h) {
    ov_x0 = std::min(ov_x0, std::max(0, x)), ov_y0 = std::min(ov_y0, std::max(0, y));
    ov_x1 = std::max(ov_x1, std::min(1280, x + w)), ov_y1 = std::max(ov_y1, std::min(720, y + h));
}
// a button's sign: a light disc with a dark + or - in it
static void ov_button(int cx, int cy, bool plus, u32 disc, u32 sign) {
    constexpr int r = 13;
    for (int j = -r; j <= r; j++)
        for (int i = -r; i <= r; i++) {
            const int x = cx + i, y = cy + j;
            if (i * i + j * j > r * r + r || x < 0 || x >= 1280 || y < 0 || y >= 720) continue;
            const bool bar = (abs(j) <= 1 && abs(i) <= 7) || (plus && abs(i) <= 1 && abs(j) <= 7);
            overlay_px[y * 1280 + x] = bar ? sign : disc;
        }
    ov_bounds(cx - r, cy - r, 2 * r + 1, 2 * r + 1);
}
// over_bar: the shader bar is at the bottom too, so the words go above it
static void draw_hint(bool over_bar) {
    const u64 f = g_frame, end = hint_end;
    if (f >= end + k_hint_slide) return;
    constexpr int k_high = 132;
    const int off = f > end ? (int)((f - end) * (f - end) * k_high / (k_hint_slide * k_hint_slide)) : 0;  // (faster as it goes)
    const int top = 720 - k_high + off;
    for (int y = std::max(top, 0); y < 720; y++) {  // the shade: clear at its top, dark at the bottom
        const int a = std::min(200, (y - top) * (y - top) * 200 / (k_high * k_high) + (y - top) * 60 / k_high);
        const u32 c = (u32)a << 24;
        for (int x = 0; x < 1280; x++) overlay_px[y * 1280 + x] = c;
    }
    ov_bounds(0, top, 1280, 720 - top);
    static const char *const k_part[3] = {k_desktop ? "Press Escape, or" : "Press", "and", k_desktop ? "together, for the menu" : "together for the menu"};
    const int w = ((int)strlen(k_part[0]) + (int)strlen(k_part[1]) + (int)strlen(k_part[2])) * 16 + 4 * 14 + 2 * 27;
    int x = (1280 - w) / 2;
    const int y = 720 - 44 - (over_bar ? 36 : 0) + off;
    constexpr u32 k_text = 0xd8f0f0f0u, k_disc = 0xe0f0f0f0u, k_sign = 0xff202020u;
    ov_text(x, y, k_part[0], k_text), x += (int)strlen(k_part[0]) * 16 + 14;
    ov_button(x + 13, y + 8, true, k_disc, k_sign), x += 27 + 14;
    ov_text(x, y, k_part[1], k_text), x += (int)strlen(k_part[1]) * 16 + 14;
    ov_button(x + 13, y + 8, false, k_disc, k_sign), x += 27 + 14;
    ov_text(x, y, k_part[2], k_text);
}
static void draw_toast() {
    const int l = toast_layout;
    if (l == -1 || l >= layouts::count() || g_frame >= toast_until) return;
    std::lock_guard<std::mutex> lk(menu_m);
    const std::string name = l < 0 ? toast_note : layouts::at(l).name.substr(0, 40) + (layouts::swapped() ? " (swapped)" : "");
    const int tw = (int)name.size() * 16 + 24;
    ov_rect(1280 - 8 - tw, 40, tw, 30, 0xb0000000u);
    ov_text(1280 - 8 - tw + 12, 47, name.c_str(), OV_TEXT);
}

// The lid closed, for as long as it is: a game that sleeps stands still, which nothing else would explain
static void draw_lid() {
    if (!kernel::lid_closed()) return;
    const unsigned held = cfg.combos.held[controls::LID];
    const char *const click = cfg.l3_action == 5 && !cfg.buttons.uses(controls::L3) ? "Left stick click"
                              : cfg.r3_action == 5 && !cfg.buttons.uses(controls::R3) ? "Right stick click" : nullptr;
    const std::string line[2] = {"The 3DS's lid is closed", held ? controls::combo_name(held) + " opens it" : click ? std::string(click) + " opens it"
                                                                 : "To open it: + and - together, Controls"};
    const int tw = (int)std::max(line[0].size(), line[1].size()) * 16 + 32;
    ov_rect((1280 - tw) / 2, 8, tw, 58, 0xd0000000u);
    for (int i = 0; i < 2; i++) ov_text((1280 - (int)line[i].size() * 16) / 2, 17 + i * 24, line[i].c_str(), OV_TEXT);
}

// the picture, again: the menu if it's open, the frame rate and the readings if they're asked for
static void build_overlay() {
    for (int j = ov_y0; j < ov_y1; j++) memset(&overlay_px[j * 1280 + ov_x0], 0, (ov_x1 - ov_x0) * 4);
    ov_x0 = 1280, ov_y0 = 720, ov_x1 = 0, ov_y1 = 0;
    const bool menu_shown = [] {  // (the menu covers the screen: the readings under it are left out, the frame rate is in its corner)
        std::lock_guard<std::mutex> lk(menu_m);
        return menu_open;
    }();
    if (!menu_shown) draw_hint(bar_shown), draw_toast(), draw_lid();  // (first: under everything else)
    if (cfg.show_fps && !menu_shown) {
        char b[24];
        if (gpu::gl_test_mode() >= 0) snprintf(b, sizeof b, "%u FPS  TEST %d", fps_shown.load(), gpu::gl_test_mode());
        else snprintf(b, sizeof b, "%u FPS", fps_shown.load());
        ov_rect(8, 8, (int)strlen(b) * 16 + 16, 24, 0xa0000000u);
        ov_text(16, 12, b, fps_shown >= 29 ? 0xff60ff60u : fps_shown >= 20 ? 0xff60ffffu : 0xff6060ffu);
    }
    // under the frame rate, in the same corner: the readings asked for
    int top_y = cfg.show_fps ? 34 : 8;
    auto top_line = [&](const char *t, u32 c) {
        ov_rect(8, top_y, (int)strlen(t) * 16 + 16, 22, 0x90000000u);
        ov_text(16, top_y + 3, t, c);
        top_y += 22;
    };
    if (cfg.show_res && !menu_shown) {
        char b[32];
        const int sc = appletGetOperationMode() == AppletOperationMode_Console ? cfg.res_docked : cfg.res_handheld;
        if (const u32 q = gpu::gl_dynamic_quarters())  // (the dynamic resolution's, under the one chosen)
            snprintf(b, sizeof b, "%.2fx %ux%u (%dx)", q / 4.0, 100 * q, 60 * q, sc);
        else
            snprintf(b, sizeof b, "%dx %dx%d", sc, 400 * sc, 240 * sc);
        top_line(b, OV_TEXT);
        snprintf(b, sizeof b, "Picture %dp", gpu::gl_output_lines());
        top_line(b, OV_TEXT);
    }
    if (cfg.show_stats && !menu_shown) {
        static const char *const k_name[3] = {"CPU", "GPU", "RAM"};
        const u32 pct[3] = {stat_cpu.load(), stat_gpu.load(), stat_mem.load()};
        for (int i = 0; i < 3; i++) {
            char b[40], load[8] = "";
            if (pct[i] != ~0u) snprintf(load, sizeof load, " %3u%%", pct[i]);
            if (const u32 mhz = stat_hz[i] / 1000000) snprintf(b, sizeof b, "%s %4u MHz%s", k_name[i], mhz, load);
            else if (*load) snprintf(b, sizeof b, "%s%s", k_name[i], load);
            else continue;
            top_line(b, pct[i] != ~0u && pct[i] >= 90 ? 0xff60ffffu : OV_TEXT);
        }
    }
    {  // the shaders being made in the background: a count in the top right corner while it lasts
        u32 done = 0, total = 0;
        gpu::gl_preload_progress(&done, &total);
        if (total && done < total) {
            char b[40];
            snprintf(b, sizeof b, "Shaders %u/%u", done, total);
            const int tw = (int)strlen(b) * 16 + 16;
            ov_rect(1280 - 8 - tw, 8, tw, 24, 0xa0000000u);
            ov_text(1280 - tw, 12, b, 0xffe8e8e8u);
        }
    }
#ifdef RECOMP_UNIVERSAL
    if (usb::waiting()) {
        static const char *const k_lines[] = {"The USB drive isn't answering: put it back in.", "The game goes on by itself when it is there."};
        ov_rect(640 - 408, 320, 816, 76, 0xe0000000u);
        for (int i = 0; i < 2; i++) ov_text(640 - (int)strlen(k_lines[i]) * 8, 334 + 26 * i, k_lines[i], i ? OV_TEXT : 0xff60ffffu);
    }
#endif
    if (bar_shown) {  // the shaders being made during the game: a bar at the bottom
        char b[48];
        if (bar_total) snprintf(b, sizeof b, "Compiling shaders %u/%u", bar_made, bar_total);
        else snprintf(b, sizeof b, "Compiling shaders: %u", bar_made);
        const int tw = (int)strlen(b) * 16, bw = 240, w = tw + bw + 48, x = (1280 - w) / 2, y = 720 - 8 - 28;
        ov_rect(x, y, w, 28, 0xa0000000u);
        ov_text(x + 12, y + 6, b, 0xffe8e8e8u);
        const int bx = x + 12 + tw + 24, fill = bar_total ? (int)((u64)bw * std::min(bar_made, bar_total) / bar_total) : bw;
        ov_rect(bx, y + 10, bw, 8, 0xff404040u);
        ov_rect(bx, y + 10, fill, 8, bar_total ? 0xff40c0ffu : 0xff808080u);
    }
    std::lock_guard<std::mutex> lk(menu_m);
    if (editor().active) {
        ui::Canvas c{overlay_px, 1280};
        editor().draw(c);
        ov_x0 = ov_y0 = 0, ov_x1 = 1280, ov_y1 = 720;
    } else if (menu_open) {
        ui::Screen s = menu_screen();
        // The advice while a verdict stands (menu_advice), and in the log once per change, so a console's log tells what the user saw
        // (2026-12-08)
        const std::vector<std::string> advice = menu_advice();
        {
            std::string &logged = advice_logged, all;
            for (const std::string &l : advice) all += (all.empty() ? "" : " | ") + l;
            if (all != logged) {
                logged = all;
                if (all.empty()) LOG("[switch] menu advice: none now (the verdict no longer stands)\n");
                else LOG("[switch] menu advice shown: %s\n", all.c_str());
            }
            advice_shown = true;  // (redrawn once a second: the clocks running now, in the advice and in the line under the title)
        }
        if (!advice.empty()) {
            s.marked = S_GRAPHICS;
            if (menu_section == S_GRAPHICS && !menu_rows) {
                s.about.clear();
                for (const std::string &l : advice) s.about.push_back({l, l[0] == '!' ? ui::S_WARN : ui::S_TEXT});
            }
        }
#if !defined(__SWITCH2__) && !defined(TORONJA_DESKTOP)
        {  // The clocks recommended for this game and not running now, for the player to set with a clock tool: the line under the title
            int rec[clocks::COUNT];
            u32 minutes, hz[3];
            recommended(rec, &minutes);
            console_clocks(hz);
            const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
            const int want[3] = {rec[clocks::CPU], docked ? rec[clocks::GPU_DOCKED] : rec[clocks::GPU_HANDHELD], rec[clocks::MEM]};
            static const char *const k_name[3] = {"CPU", "GPU", "RAM"};
            std::string line;
            for (int i = 0; i < 3; i++)
                if (want[i] && hz[i] && (int)(hz[i] / 1000000) + 5 < want[i])
                    line += (line.empty() ? "" : ", ") + std::string(k_name[i]) + " " + std::to_string(want[i]);
            if (!line.empty()) s.status = {"Recommended: " + line + " MHz (now " + std::to_string(hz[0] / 1000000) + ", " +
                                           std::to_string(hz[1] / 1000000) + ", " + std::to_string(hz[2] / 1000000) + ")", ui::S_PICK};
            else if (minutes < 5) s.status = {"Clocks: little measured yet, play a few minutes", ui::S_DIM};
            else s.status = {"Clocks: no change recommended for this game", ui::S_DIM};
        }
#endif
        ui::Canvas c{overlay_px, 1280};
        ui::draw(c, s);
        ov_x0 = ov_y0 = 0, ov_x1 = 1280, ov_y1 = 720;
    }
    if (const int left = quit_left) {  // + and - held: the count before the game closes, over everything
        char b[64];
        snprintf(b, sizeof b, "Closing the game in %d s (keep holding + and -)", left);
        const int w = (int)strlen(b) * 16 + 40, x = (1280 - w) / 2, y = 720 - 120;
        ov_rect(x, y, w, 44, 0xf0102080u);
        ov_text(x + 20, y + 14, b, 0xffffffffu);
    }
}

// the save slots that have a save (bit n for slot n), before the game is loaded: its program id from exheader.bin (loader.cpp reads
// it there too), and in each slot's folder (services/fs.cpp's save_data_root) a savedata/ with something in it, or an extdata/
static unsigned slots_used(const std::string &dir) {
    u64 id = 0;
    if (FILE *f = fopen((dir + "/exheader.bin").c_str(), "rb")) {
        u8 b[8];
        if (fseek(f, 0x200, SEEK_SET) == 0 && fread(b, 1, 8, f) == 8)
            for (int i = 7; i >= 0; i--) id = id << 8 | b[i];
        fclose(f);
    }
    if (!id) return 0;
    char tid[32];
    snprintf(tid, sizeof tid, "%016llx", (unsigned long long)id);
    const std::string root = g_save_base + "/" + tid;
    unsigned used = 0;
    for (int n = 1; n <= 9; n++) {
        const std::string d = n == 1 ? root : root + "/slot" + std::to_string(n);
        bool has = false;
        if (DIR *sd = opendir((d + "/savedata").c_str())) {
            while (struct dirent *e = readdir(sd))
                if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) { has = true; break; }
            closedir(sd);
        }
        if (!has)
            if (DIR *ed = opendir((d + "/extdata").c_str())) has = true, closedir(ed);
        if (has) used |= 1u << n;
    }
    return used;
}

// the game's options into its own file (launch_switch.cpp's), when the menu closes
static void save_game_options() {
    launch::Options o = launch::defaults();
    o.res_handheld = cfg.res_handheld, o.res_docked = cfg.res_docked, o.layout = cfg.layout, o.show_fps = cfg.show_fps, o.soft = !cfg.gl;
    o.precise_choice = precise_choice, o.gpu_effects = cfg.gpu_effects, o.gpu_vs = cfg.gpu_vs ? 1 : 0, o.shader_bar = cfg.shader_bar;
    o.r3_layouts = r3_layouts;
    o.show_res = cfg.show_res, o.show_stats = cfg.show_stats;
    o.log_level = cfg.log_level;
    o.local_play = cfg.local_play;
    o.one_eye = cfg.one_eye;
    o.second_core = cfg.second_core;
    o.fast_loads = cfg.fast_loads;
    o.l3_action = cfg.l3_action, o.r3_action = cfg.r3_action, o.pointer_stick = cfg.pointer_stick;
    o.buttons = cfg.buttons, o.combos = cfg.combos, o.overlay = cfg.overlay, o.sleep_lid = cfg.sleep_lid;
    o.new_3ds = cfg.new_3ds;
    o.start_view = cfg.start_view;
    o.fps60 = cfg.fps60;
    o.fsr = cfg.fsr, o.filter = cfg.filter;
    o.dyn_res = cfg.dyn_res, o.output = cfg.output, o.aspect = cfg.aspect, o.aspect_bottom = cfg.aspect_bottom;
    o.cheats = cfg.cheats;
    o.language = g_settings.language, o.language_known = true;
    o.save_slot = kernel::g_save_slot;
    launch::save_options(game_name(), o, restored);  // (restored: the renderer and the screen before the game too)
    measured_save();
}

// the filter chosen, to the renderer ("" for none, or for one that isn't there any more)
static void set_filter() {
    if (filters::list().empty()) filters::open(CARD "/3ds-nx/filters");
    const int i = filters::named(cfg.filter);
    gpu::gl_set_filter(i < filters::PLAIN ? "" : filters::list()[(size_t)i].text);
}

// the screens' proportions, to the layouts (what the GPU draws follows them: wide_follow_layout)
static void use_aspect() {
    if (editor().active) return;
    layouts::shape(0) = cfg.aspect, layouts::shape(1) = cfg.aspect_bottom, overlay_dirty = true;
}

// every option of the game back to its default: what launch::defaults() says, the language the console's
static void restore_defaults() {
    const launch::Options d = launch::defaults();
    cfg.res_handheld = d.res_handheld, cfg.res_docked = d.res_docked;
    gpu::gl_set_scale(cfg.res_handheld, cfg.res_docked);
    cfg.layout = d.layout, layout_index = d.layout;
    cfg.show_fps = d.show_fps, cfg.shader_bar = d.shader_bar;
    cfg.gpu_effects = d.gpu_effects, gpu::gl_set_effects(cfg.gpu_effects);
    cfg.gpu_vs = d.gpu_vs;
    cfg.show_res = d.show_res, cfg.show_stats = d.show_stats;
    cfg.log_level = d.log_level, rt_log_set_level(cfg.log_level);
    cfg.local_play = d.local_play;
    cfg.one_eye = d.one_eye, kernel::gsp_set_one_eye(cfg.one_eye);
    cfg.second_core = d.second_core, kernel::set_second_core(second_core_on());
    cfg.fast_loads = d.fast_loads, kernel::fs_set_fast_loads(cfg.fast_loads);
    cfg.l3_action = d.l3_action, cfg.r3_action = d.r3_action, cfg.pointer_stick = d.pointer_stick;
    cfg.buttons = d.buttons, cfg.combos = d.combos, cfg.overlay = d.overlay, cfg.sleep_lid = d.sleep_lid, layouts::set_overlay(cfg.overlay);
    cfg.start_view = d.start_view;
    cfg.new_3ds = d.new_3ds != 0;
    cfg.fps60 = d.fps60, gpu::gl_fps60_set(cfg.fps60);
    cfg.fsr = d.fsr, gpu::gl_set_fsr(cfg.fsr);
    cfg.filter = d.filter, set_filter();
    cfg.dyn_res = d.dyn_res, gpu::gl_set_dynamic_res(cfg.dyn_res);
    cfg.output = d.output, gpu::gl_set_output(cfg.output);
    cfg.aspect = d.aspect, cfg.aspect_bottom = d.aspect_bottom, use_aspect();
    r3_layouts = d.r3_layouts;
    precise_choice = d.precise_choice;
    cfg.shader_wait = shader_wait_file, gpu::gl_set_shader_wait(cfg.shader_wait, cfg.shader_wait_ms);
    if (g_settings.language != -1) g_settings.language = -1, settings_save();
}

// The console's keyboard for the menu: a number to search for (place 0), or the one to write at a place of the game's memory. On a thread
// of its own, as the game's keyboard is; the menu takes no press until it is done.
static void menu_keyboard(u32 place, cheats::Type type, std::string initial) {
    SwkbdConfig kbd;
    char out[64] = {};
    bool ok = false;
    if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetInitialText(&kbd, initial.c_str());
        swkbdConfigSetGuideText(&kbd, type == cheats::T_FLOAT ? "A number, such as 12.5" : "A number (0x before it: hexadecimal)");
        swkbdConfigSetStringLenMax(&kbd, 20);
        ok = R_SUCCEEDED(swkbdShow(&kbd, out, sizeof out));
        swkbdClose(&kbd);
    }
    if (ok) {
        std::lock_guard<std::mutex> lk(menu_m);
        u32 bits = 0;
        const bool number = cheats::parse(type, out, &bits);
        search_note = number ? nullptr : "That is not a number of this kind.";
        if (number && place) cheats::write(type, place, bits);
        if (number && !place) search_text = out;
    }
    kb_busy = false;
    overlay_dirty = true;
}
static void ask_number(u32 place, cheats::Type type, const std::string &initial) {
    if (kb_busy.exchange(true)) return;
    std::thread(menu_keyboard, place, type, initial).detach();
}
// a step of the search, from its row
static void search_step(int row) {
    u32 bits = 0;
    const cheats::Type t = cheats::searching() ? cheats::search_type() : search_t;
    search_note = nullptr;
    if ((row == M_S_FIRST || row == M_S_EQUAL) && !cheats::parse(t, search_text, &bits)) {
        search_note = "Type the value first.";
        return;
    }
    bool ok = true;
    switch (row) {
    case M_S_FIRST: ok = cheats::search_begin(t, &bits); break;
    case M_S_ANY: ok = cheats::search_begin(t, nullptr); break;
    case M_S_EQUAL: ok = cheats::search_keep(cheats::K_EQUAL, bits); break;
    case M_S_CHANGED: ok = cheats::search_keep(cheats::K_CHANGED, 0); break;
    case M_S_SAME: ok = cheats::search_keep(cheats::K_SAME, 0); break;
    case M_S_MORE: ok = cheats::search_keep(cheats::K_MORE, 0); break;
    case M_S_LESS: ok = cheats::search_keep(cheats::K_LESS, 0); break;
    case M_S_NEW: cheats::search_end(); break;
    }
    if (!ok) search_note = "There is no memory left for a search.";
    search_places = cheats::places(100);
    if (row == M_S_FIRST || row == M_S_ANY || row == M_S_NEW) menu_sel = 0;
}

// ---- the layouts' editor (layout_editor.h), over the running game: the menu stays open under it, unseen
static void show_picture() { picture::show(layouts::at(layout_index).picture, g_game_folder); }
static bool edit_layout(bool fresh) {  // (the menu's lock is held)
    if (!editor().open(layout_index, fresh, g_game_folder)) {
        toast_note = editor().note, toast_layout = -2, toast_until = g_frame + 240;
        return false;
    }
    layout_index = editor().at, show_picture();
    return true;
}
static void name_keyboard(std::string initial) {
    SwkbdConfig kbd;
    char out[64] = {};
    bool ok = false;
    if (R_SUCCEEDED(swkbdCreate(&kbd, 0))) {
        swkbdConfigMakePresetDefault(&kbd);
        swkbdConfigSetInitialText(&kbd, initial.c_str());
        swkbdConfigSetGuideText(&kbd, "The layout's name");
        swkbdConfigSetStringLenMax(&kbd, 24);
        ok = R_SUCCEEDED(swkbdShow(&kbd, out, sizeof out));
        swkbdClose(&kbd);
    }
    if (ok) {
        std::lock_guard<std::mutex> lk(menu_m);
        if (editor().active) editor().named(out);
    }
    kb_busy = false;
    overlay_dirty = true;
}
// (the hid thread) true: the editor is on
static bool editor_step(u64 down, u64 held, const HidAnalogStickState &l, const HidAnalogStickState &r) {
    std::lock_guard<std::mutex> lk(menu_m);
    static u64 before;
    const u64 now = armGetSystemTick();
    if (!editor().active) return before = now, false;
    if (kb_busy) return before = now, true;
    layout_editor::Input in;
    in.down = down, in.held = held;
    in.lx = l.x / 32767.0f, in.ly = l.y / 32767.0f, in.rx = r.x / 32767.0f, in.ry = r.y / 32767.0f;
    HidTouchScreenState t{};
    in.touch = hidGetTouchScreenStates(&t, 1) && t.count > 0;
    if (in.touch) in.tx = (int)t.touches[0].x, in.ty = (int)t.touches[0].y;
    in.seconds = std::min(0.05f, (float)(armTicksToNs(now - before) / 1000) / 1e6f), before = now;
    const unsigned ev = editor().step(in);
    if (ev & layout_editor::NAME && !kb_busy.exchange(true)) std::thread(name_keyboard, editor().layout().name).detach();
    if (ev & layout_editor::CLOSED) {
        const int at = editor().at;
        if (editor().layout().gone) layout_index = 0;
        else if (at < 32) r3_layouts |= 1u << at;
        cfg.layout = layout_index;
        menu_sel = 0;
        if (!editor().note.empty()) toast_note = editor().note, toast_layout = -2, toast_until = g_frame + 150;
    }
    if (ev & (layout_editor::PICTURE | layout_editor::CLOSED)) show_picture();
    if (ev) overlay_dirty = true;
    return true;
}

// one press while the menu is open (the hid thread). toggle: + and - pressed together (they close it too); tx, ty: a touch that began
// (-1: none). true when it closed
static bool menu_input(u64 down, bool toggle, int tx, int ty) {
    std::lock_guard<std::mutex> lk(menu_m);
    if (kb_busy) return false;  // (the keyboard is up)
    const u64 k_up = HidNpadButton_Up | HidNpadButton_StickLUp, k_down = HidNpadButton_Down | HidNpadButton_StickLDown,
              k_left = HidNpadButton_Left | HidNpadButton_StickLLeft, k_right = HidNpadButton_Right | HidNpadButton_StickLRight;
    bool close = toggle;
    if (tx >= 0) {
        const ui::Hit h = ui::hit(menu_screen(), tx, ty);
        if (h.kind != ui::Hit::NONE) restore_asked = false;
        switch (h.kind) {
        case ui::Hit::BACK: down |= HidNpadButton_B; break;
        case ui::Hit::SECTION: menu_section = h.index, menu_rows = false, menu_sel = 0, close_asked = false; break;
        case ui::Hit::BUTTON:
            if (menu_section != B_RESUME + h.index) close_asked = false;
            menu_section = B_RESUME + h.index, menu_rows = false, down |= HidNpadButton_A;
            break;
        case ui::Hit::ROW:
            close_asked = false;
            if (menu_rows && menu_sel == h.index) down |= h.step < 0 ? HidNpadButton_Left : HidNpadButton_A;
            else if (h.step) down |= h.step < 0 ? HidNpadButton_Left : HidNpadButton_Right;
            menu_rows = true, menu_sel = h.index;
            break;
        default: break;
        }
    }
    const std::vector<int> items = menu_items(menu_section);
    const int n = (int)items.size();
    int step = 0;
    if (!menu_rows) {
        if (down & (k_up | k_down)) {
            menu_section = (menu_section + (down & k_up ? B_END - 1 : 1)) % B_END;
            menu_sel = 0, close_asked = restore_asked = false;
        } else if (down & HidNpadButton_B) {
            close = true;
        } else if (menu_section == B_RESUME) {
            if (down & HidNpadButton_A) close = true;
        } else if (menu_section == B_CLOSE) {
            if (down & HidNpadButton_A) {
                if (close_asked) quit_requested = true;
                close_asked = true;
            }
        } else if (down & (HidNpadButton_A | k_right)) {
            menu_rows = true, menu_sel = 0;
        }
    } else {
        menu_sel = std::clamp(menu_sel, 0, n - 1);
        if (down & (k_up | k_down)) menu_sel = (menu_sel + (down & k_up ? n - 1 : 1)) % n, restore_asked = false;
        else if (down & HidNpadButton_B) {  // the search back to the cheats, anything else to the sections
            if (menu_section == S_CHEATS && search_view) search_view = false, menu_sel = 1;
            else menu_rows = false, restore_asked = false;
        } else {
            step = down & k_left ? -1 : (down & (k_right | HidNpadButton_A)) ? 1 : 0;
        }
        if (down) combo_note = nullptr;
        const int it = items[(size_t)menu_sel];
        if (it >= M_PLACE_BASE && (size_t)(it - M_PLACE_BASE) < search_places.size()) {  // a place the search found
            const u32 at = search_places[(size_t)(it - M_PLACE_BASE)];
            const cheats::Type t = cheats::search_type();
            const u32 v = cheats::read(t, at);
            if (down & HidNpadButton_A) ask_number(at, t, cheats::show(t, v));
            if (down & HidNpadButton_X) cheats::hold(t, at, v, !cheats::held(at));
            if (down & HidNpadButton_Y) {
                const bool kept = cheats::keep_as_cheat(t, at, v);
                search_note = kept ? "Kept as a cheat, on." : "It could not be written to the cheats' file.";
            }
            step = 0;
        }
        if (it >= M_COMBO_BASE && it < M_COMBO_BASE + controls::ACTIONS && down & HidNpadButton_X) cfg.combos.held[it - M_COMBO_BASE] = 0;
    }
    if (step && !close) {
        const int it = items[(size_t)menu_sel];
        switch (it) {
        case M_RES_HANDHELD: cfg.res_handheld = (cfg.res_handheld - 1 + step + launch::k_res_most) % launch::k_res_most + 1; gpu::gl_set_scale(cfg.res_handheld, cfg.res_docked); break;
        case M_RES_DOCKED: cfg.res_docked = (cfg.res_docked - 1 + step + launch::k_res_most) % launch::k_res_most + 1; gpu::gl_set_scale(cfg.res_handheld, cfg.res_docked); break;
        case M_LOG_LEVEL:  // normal, detailed, crashes only; at once
            cfg.log_level = cfg.log_level == LOG_NORMAL ? (step > 0 ? LOG_DETAILED : LOG_CRASHES)
                          : cfg.log_level == LOG_DETAILED ? (step > 0 ? LOG_CRASHES : LOG_NORMAL)
                                                         : (step > 0 ? LOG_NORMAL : LOG_DETAILED);
            rt_log_set_level(cfg.log_level);
            break;
        case M_SHOW_RES: cfg.show_res = !cfg.show_res; break;
        case M_LOCAL_PLAY: cfg.local_play = (cfg.local_play + 3 + step) % 3; break;
        case M_ONE_EYE: cfg.one_eye = !cfg.one_eye, kernel::gsp_set_one_eye(cfg.one_eye); break;
        case M_SECOND_CORE: cfg.second_core = !second_core_on(), kernel::set_second_core(second_core_on()); break;
        case M_LOADS: cfg.fast_loads = (cfg.fast_loads + 4 + step) % 4, kernel::fs_set_fast_loads(cfg.fast_loads); break;
        case M_L3: if (!cfg.buttons.uses(controls::L3)) cfg.l3_action = (cfg.l3_action + 6 + step) % 6; break;
        case M_R3: if (!cfg.buttons.uses(controls::R3)) cfg.r3_action = (cfg.r3_action + 6 + step) % 6; break;
        case M_POINTER_STICK: cfg.pointer_stick = !cfg.pointer_stick; break;
        case M_LID: kernel::lid_set(!kernel::lid_closed()); break;
        case M_SLEEP_LID: cfg.sleep_lid = !cfg.sleep_lid; break;
        case M_BUTTONS_BACK: if (down & HidNpadButton_A) cfg.buttons = {}; break;
        case M_OVER_SIZE: cfg.overlay.size = std::clamp(cfg.overlay.size + step * 2, 16, 50), layouts::set_overlay(cfg.overlay); break;
        case M_OVER_OPACITY: cfg.overlay.opacity = std::clamp(cfg.overlay.opacity + step * 10, 10, 100), layouts::set_overlay(cfg.overlay); break;
        case M_OVER_CORNER: cfg.overlay.corner = (cfg.overlay.corner + 4 + step) % 4, layouts::set_overlay(cfg.overlay); break;
        case M_COINS:  // (tens; past an end, the other one)
            if (coins >= 0) coins = step > 0 ? (coins >= 300 ? 0 : std::min(300, coins / 10 * 10 + 10)) : coins <= 0 ? 300 : (coins - 1) / 10 * 10;
            break;
        case M_START_VIEW: cfg.start_view = !cfg.start_view; break;
        case M_NEW_3DS: cfg.new_3ds = !cfg.new_3ds; break;
        case M_SHOW_STATS: cfg.show_stats = !cfg.show_stats; break;
        case M_FPS: cfg.show_fps = !cfg.show_fps; break;
        case M_FPS60: cfg.fps60 = launch::fps60_step(cfg.fps60, step), gpu::gl_fps60_set(cfg.fps60); break;
        case M_DYN_RES: cfg.dyn_res = (cfg.dyn_res + step + 3) % 3, gpu::gl_set_dynamic_res(cfg.dyn_res); break;
        case M_ASPECT: if (!layouts::game_wide()) cfg.aspect = (cfg.aspect + aspect::k_3ds + step) % aspect::k_3ds, use_aspect(); break;
        case M_ASPECT_BOTTOM: cfg.aspect_bottom = (cfg.aspect_bottom + aspect::k_3ds + step) % aspect::k_3ds, use_aspect(); break;
        case M_OUTPUT: cfg.output = output::step(cfg.output, step), gpu::gl_set_output(cfg.output); break;
        case M_FILTER: {
            const int i = filters::next_3ds(filters::named(cfg.filter), step);
            cfg.filter = i ? filters::list()[(size_t)i].file : "", set_filter();
            break;
        }
        case M_FSR: cfg.fsr = launch::fsr_step(cfg.fsr, step), gpu::gl_set_fsr(cfg.fsr); break;
        case M_CHEATS: cfg.cheats = !cfg.cheats, cheats::set_enabled(cfg.cheats); break;
        case M_SEARCH: search_view = true, search_note = nullptr, menu_sel = 0; break;
        case M_S_TYPE: search_t = (cheats::Type)((search_t + cheats::T_COUNT + step) % cheats::T_COUNT); break;
        case M_S_VALUE: if (down & HidNpadButton_A) ask_number(0, cheats::searching() ? cheats::search_type() : search_t, search_text); break;
        case M_S_FIRST: case M_S_ANY: case M_S_EQUAL: case M_S_CHANGED: case M_S_SAME: case M_S_MORE: case M_S_LESS: case M_S_NEW:
            if (down & HidNpadButton_A) search_step(it);
            break;
        case M_LAYOUT: layout_index = layouts::step_shown(layout_index, step, r3_layouts); cfg.layout = layout_index, show_picture(); break;
        case M_EDIT:
        case M_NEW_LAYOUT:
            if (down & HidNpadButton_A && !edit_layout(it == M_NEW_LAYOUT)) close = true;
            break;
        case M_VSHADERS: cfg.gpu_vs = cfg.gpu_vs ? 0 : 1; break;  // switch_gpu_vs_mode() reads it at each draw
        case M_PRECISE: {  // game's choice, on, off; from the next start (gl_precise_position is read before the first shader)
            static const int k_order[] = {-1, 1, 0};
            int at = 0;
            while (at < 2 && k_order[at] != precise_choice) at++;
            precise_choice = k_order[(at + step + 3) % 3];
            break;
        }
        case M_SHADER_BAR: cfg.shader_bar = !cfg.shader_bar; break;
        case M_SHADER_WAIT:  // for this session (switch.txt's shader_wait is where each start begins); the GPU thread reads it at each draw
            cfg.shader_wait = (cfg.shader_wait + 5 + step) % 5;
            gpu::gl_set_shader_wait(cfg.shader_wait, cfg.shader_wait_ms);
            break;
        case M_RESTORE:
            if (down & HidNpadButton_A) {
                if (restore_asked) restore_defaults(), restored = true, restore_asked = false;
                else restore_asked = true;
            }
            break;
        case M_LOGFRAME:  // the first frame drawn after the menu closes, every draw of it, in the game's log.txt
            if (down & HidNpadButton_A) gpu::gl_log_frame(), frame_asked = true;
            break;
        case M_EFFECTS:
            cfg.gpu_effects = !cfg.gpu_effects;
            gpu::gl_set_effects(cfg.gpu_effects);
            break;
        case M_LANGUAGE: {  // the console's, then each the game has (its regions'), in turn
            const u32 offered = kernel::cfg_languages();
            int l = g_settings.language;
            for (int k = 0; k < 13; k++) {
                l += step;
                if (l < -1) l = 11;
                if (l > 11) l = -1;
                if (l == -1 || (offered >> l & 1)) break;
            }
            g_settings.language = l;
            settings_save();  // the game's settings.ini: it takes the language at its next start
            break;
        }
        case M_SHARE:  // (the network thread makes the link: a local wireless network takes the console off its Wi-Fi meanwhile)
            share_mode = (share_mode + 3 + step) % 3;
            if (share_mode) share::start(share_mode);
            else share::stop();
            break;
        default:
            if (it >= M_CHEAT_BASE) {
                cheats::set(it - M_CHEAT_BASE, !cheats::on(it - M_CHEAT_BASE));
            } else if (it >= M_BUTTON_BASE) {
                cfg.buttons.step(it - M_BUTTON_BASE, step);
            } else if (it >= M_COMBO_BASE) {
                if (down & HidNpadButton_A) combo_note = nullptr, combo_asked = it - M_COMBO_BASE;
            } else if (it >= M_R3_BASE) {  // a layout in or out of R3's turn
                const unsigned bit = 1u << (it - M_R3_BASE);
                if ((r3_layouts & ~bit) & layouts::all_bits()) r3_layouts ^= bit;  // (one at least stays on)
            }
            break;
        }
    }
    if (close) {
        menu_open = false;
        if (coins >= 0 && coins != coins_file) {
            const bool kept = kernel::set_play_coins(coins);
            LOG("[switch] Play Coins: %d to %d%s\n", coins_file, coins, kept ? "" : ", not written (the game has the file open?)");
        }
        coins = coins_file = -1;
        frame_asked = restore_asked = close_asked = false;
        cheats::save();
        advice_shown = false, advice_logged.clear();  // (shown again at the next opening, it is logged again)
        cfg.layout = layout_index;  // (R3's last choice too: the layout shown is the one kept)
        save_game_options();
        restored = false;
        LOG("[switch] menu closed: resolution %dx handheld, %dx docked; fps %d; layout %d (R3 %x); gpu effects %d; vertex shaders %s; "
            "language %d; exact vertex depth %d; shader bar %d; shader_wait %d; show resolution %d, clocks %d; log %d; 60 fps %d\n", cfg.res_handheld, cfg.res_docked, (int)cfg.show_fps,
            cfg.layout, r3_layouts, (int)cfg.gpu_effects, cfg.gpu_vs ? "GPU" : "CPU", g_settings.language, precise_choice, (int)cfg.shader_bar, cfg.shader_wait,
            (int)cfg.show_res, (int)cfg.show_stats, cfg.log_level, (int)cfg.fps60);
    }
    overlay_dirty = true;
    return close;
}

// the frame rate, once a second (the GPU thread's or present_thread's presenting asks)
static bool overlay_tick() {  // true: the overlay's picture changed
    static u64 last_frame;
    static u32 last_swaps, last_pictures;
    if (g_frame >= last_frame + 60) {
        const u32 sw = kernel::gsp_swaps(0);
        const u64 over = std::max<u64>(1, g_frame - last_frame);
        fps_game = (u32)((sw - last_swaps) * 60 / over);
        // (what is seen: the option on, the corner said the game's 30 with 60 on the screen)
        fps_shown = cfg.gl && cfg.fps60 ? (u32)((top_pictures - last_pictures) * 60 / over) : fps_game.load();
        last_swaps = sw, last_pictures = top_pictures;
        last_frame = g_frame;
#ifdef RECOMP_UNIVERSAL
        if (static bool usb_waited; usb_waited != usb::waiting()) usb_waited = !usb_waited, overlay_dirty = true;
#endif
        if (cfg.show_fps || cfg.show_stats || advice_shown) overlay_dirty = true;  // (the advice quotes the clocks: a change of the GPU clock row shows there)
    }
    {  // the two notes: the hint drawn again each frame while it slides out, and once more when it is gone; the layout's name taken away
        static bool hint_first = true, hint_gone, toast_shown;
        const u64 end = hint_end;
        if (hint_first) hint_first = false, overlay_dirty = true;
        if (!hint_gone && g_frame >= end) overlay_dirty = true, hint_gone = g_frame >= end + k_hint_slide;
        // the game's local play began: by which way, for six seconds (two consoles that go different ways never find each other)
        static int plays;
        if (const int n = localplay::began(); n != plays) {
            plays = n;
            std::lock_guard<std::mutex> lk(menu_m);
            toast_note = localplay::began_words(), toast_layout = -2, toast_until = g_frame + 360, overlay_dirty = true;
        }
        const bool toast = toast_layout != -1 && g_frame < toast_until;
        if (toast != toast_shown) toast_shown = toast, overlay_dirty = true;
    }
    {  // the shader count: redrawn twice a second while it runs, once more when it ends; and the console's fast-load mode for as long
        // (the system's own loading-screen mode, CPU at 1785 MHz: the compiling is this thread's, and a third shorter with it), off after
        static u32 shown = ~0u;
        static u64 last;
        static bool boosting;
        u32 done = 0, total = 0;
        gpu::gl_preload_progress(&done, &total);
        const bool running = total && done < total;
        if (done != shown && (g_frame >= last + 30 || !running)) {
            shown = done;
            last = g_frame;
            overlay_dirty = true;
        }
        if (running != boosting) {
            boosting = running;
            appletSetCpuBoostMode(running ? ApmCpuBoostMode_FastLoad : ApmCpuBoostMode_Normal);
            clocks::boosting(running);  // (a CPU clock this game chose: asked for again when the mode ends)
        }
        // the shaders made during the game (after the preload): a burst begins with the first made or waiting, and ends a second after
        // the last, with none waiting
        static u32 base_made, last_made = ~0u, last_waiting;
        static u64 last_change, last_drawn;
        u32 waiting = 0, made = 0;
        gpu::gl_runtime_shaders(&waiting, &made);
        if (last_made == ~0u || running) last_made = made, base_made = made;  // (the preload's are its count's)
        const bool changed = made != last_made || waiting != last_waiting;
        if (changed) {
            if (!bar_shown && cfg.shader_bar && !running) base_made = last_made, bar_shown = true;
            last_made = made, last_waiting = waiting, last_change = g_frame;
        }
        if (bar_shown) {
            bar_made = made - base_made;
            bar_total = waiting ? bar_made + waiting : 0;
            if (!cfg.shader_bar || (!waiting && g_frame >= last_change + 60)) bar_shown = false, base_made = made, overlay_dirty = true;
            else if (changed && g_frame >= last_drawn + 15) last_drawn = g_frame, overlay_dirty = true;
        }
    }
    if (cfg.show_res) {  // (the dynamic resolution's changes are the renderer's, which doesn't ask for the overlay again)
        static u32 last;
        if (const u32 q = gpu::gl_dynamic_quarters(); q != last) last = q, overlay_dirty = true;
    }
    if (menu_open) {  // (a new measure of what the filter takes)
        static u32 last;
        u32 shown_us, all_us;
        gpu::gl_measured(&shown_us, &all_us);
        if (all_us != last) last = all_us, overlay_dirty = true;
    }
    if (!overlay_dirty.exchange(false)) return false;
    build_overlay();
    return true;
}
static bool overlay_visible() { return ov_x1 > ov_x0; }

// present_thread's: the overlay blended into the framebuffer, where it isn't clear
static void blend_overlay(u32 *px, u32 stride) {
    for (int j = ov_y0; j < ov_y1; j++)
        for (int i = ov_x0; i < ov_x1; i++) {
            const u32 o = overlay_px[j * 1280 + i], a = o >> 24;
            if (!a) continue;
            u32 &d = px[j * stride + i];
            u32 r = 0;
            for (int k = 0; k < 24; k += 8) r |= ((((o >> k) & 255) * a + ((d >> k) & 255) * (255 - a)) / 255) << k;
            d = r | 0xff000000u;
        }
}
// (the same for the picture a layout has around the screens)
static void blend_picture(const u32 *from, u32 *px, u32 stride) {
    for (int j = 0; j < 720; j++)
        for (int i = 0; i < 1280; i++) {
            const u32 o = from[j * 1280 + i], a = o >> 24;
            u32 &d = px[j * stride + i];
            u32 r = 0;
            if (a == 255) r = o;
            else for (int k = 0; k < 24; k += 8) r |= ((((o >> k) & 255) * a + ((d >> k) & 255) * (255 - a)) / 255) << k;
            d = r | 0xff000000u;
        }
}

static void hid_thread() {
    PadState pad;
    padInitializeAny(&pad);  // handheld, or the first controller
    hidInitializeTouchScreen();
    // Motion as Toronja (Citra on the Switch, src/citra_switch/citra_switch.cpp's StartSixAxis and PollMotion) reads it, where it felt
    // right: the sensor of whatever is held (handheld, a Pro Controller, both Joy-Con or one), and in handheld the console's own
    // SevenSixAxis sensor first, which skips the Joy-Con's processing (an aim in game Z1 drifted slowly back on its own with
    // the handheld Joy-Con's, 2026-12-08)
    enum { kHandheld, kFullKey, kDualLeft, kDualRight, kLeft, kRight };
    HidSixAxisSensorHandle six[6];
    hidGetSixAxisSensorHandles(&six[kHandheld], 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
    hidGetSixAxisSensorHandles(&six[kFullKey], 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
    hidGetSixAxisSensorHandles(&six[kDualLeft], 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
    hidGetSixAxisSensorHandles(&six[kLeft], 1, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyLeft);
    hidGetSixAxisSensorHandles(&six[kRight], 1, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyRight);
    for (auto &h : six) hidStartSixAxisSensor(h);
    const bool seven_init = R_SUCCEEDED(hidInitializeSevenSixAxisSensor());
    const bool seven = seven_init && R_SUCCEEDED(hidStartSevenSixAxisSensor());
    if (!seven) LOG("[switch] no SevenSixAxis sensor: motion from the controllers' sensors only\n");
#ifdef __SWITCH2__
    // A Joy-Con 2 slid on a table as a mouse (libounce's PadPointer, over hid's Nmouse): the bottom screen touched where it points, with
    // L/ZL or R/ZR held. A console or system that has no Nmouse just has no such pointer.
    static PadPointer mouse;
    const Result mouse_rc = padPointerInitialize(&mouse, 1280, 720);
    if (R_FAILED(mouse_rc)) LOG("[switch] no Joy-Con mouse (%x): touch and the L3 pointer only\n", mouse_rc);
#endif

    const auto period = nanoseconds(1000000000ll / 234);
    auto next = steady_clock::now();
    unsigned kb_serial = ~0u;
    for (;;) {
        next += period;
        std::this_thread::sleep_until(next);
        if (steady_clock::now() - next > period * 8) next = steady_clock::now();
        if (hid_stop) {
            for (auto &h : six) hidStopSixAxisSensor(h);
            if (seven) hidStopSevenSixAxisSensor();
            if (seven_init) hidFinalizeSevenSixAxisSensor();
#ifdef __SWITCH2__
            if (R_SUCCEEDED(mouse_rc)) padPointerExit(&mouse);
#endif
            hid_stopped = true;
            return;
        }
        padUpdate(&pad);
        const u64 local_held = padGetButtons(&pad);
        u64 held = local_held;
        u64 down = padGetButtonsDown(&pad);
        HidAnalogStickState ls = padGetStickPos(&pad, 0), rs = padGetStickPos(&pad, 1);
        // the receiver's pad (screen sharing), with this console's: its buttons as if pressed here, its sticks where this one's are at rest
        share::Pad remote{};
        const bool has_remote = share::remote_pad(remote);
        {
            static const u64 k_bits[16] = {HidNpadButton_A, HidNpadButton_B, HidNpadButton_X, HidNpadButton_Y, HidNpadButton_Up, HidNpadButton_Down,
                                           HidNpadButton_Left, HidNpadButton_Right, HidNpadButton_L, HidNpadButton_R, HidNpadButton_Plus,
                                           HidNpadButton_Minus, HidNpadButton_ZL, HidNpadButton_ZR, HidNpadButton_StickL, HidNpadButton_StickR};
            static u64 remote_before;
            u64 remote_held = 0;
            if (has_remote)
                for (int i = 0; i < 16; i++)
                    if (remote.buttons >> i & 1) remote_held |= k_bits[i];
            held |= remote_held;
            down |= remote_held & ~remote_before;
            remote_before = remote_held;
            if (has_remote) {
                if (abs(ls.x) < 4000 && abs(ls.y) < 4000) ls.x = remote.lx, ls.y = remote.ly;
                if (abs(rs.x) < 4000 && abs(rs.y) < 4000) rs.x = remote.rx, rs.y = remote.ry;
            }
            if (const int l = share::take_layout_request(); l >= 0) layout_index = l == 1 ? 3 : l == 2 ? 2 : cfg.layout;
            wide_follow_layout();
            if (const int f = share::take_fps_request(); f >= 0) cfg.show_fps = f != 0, overlay_dirty = true;
            share::set_status(fps_shown, cfg.show_fps, layout_index == 3 ? 1 : layout_index == 2 || layout_index == 4 ? 2 : 0);
            static int share_state;
            if (const int st = share::state(); st != share_state) share_state = st, overlay_dirty = true;  // (the menu shows it)
        }

        const u32 raw = pad_bits(held);  // (as pressed, for the menu's new combination)
        // the player's combinations (the menu's Controls), and the game without their buttons until they are let go
        static controls::ComboState combo_state;
        int combo = -1;
        {
            u32 bits = raw;
            combo = combo_state.tick(cfg.combos, bits);
            const u64 gone = bits_pad(raw & ~bits);
            held &= ~gone, down &= ~gone;
        }

        // + and - pressed together: the menu, opened or closed. Held together 6 s: the game closes cleanly (frontend_run's end), a count
        // on screen from the first second. Neither reaches the game while they make the combination: a + or - alone is held back its
        // first 10 ticks (43 ms, time for the other to come), and both are kept from it until they are let go.
        constexpr u64 k_pm = HidNpadButton_Plus | HidNpadButton_Minus;
        constexpr u32 k_tick_hz = 234, k_quit_ticks = 6 * k_tick_hz, k_solo_ticks = 10;
        static u32 pm_ticks, solo_ticks;
        static bool pm_before, pm_block;
        const bool pm = (local_held & k_pm) == k_pm;  // (this console's own: the receiver's comes as a menu request)
        // a click of a stick: what the menu's Controls gives each (the pointer, the next layout, the menu)
        // (a stick whose click is a button of the game's does nothing else)
        const int click_l = (down & HidNpadButton_StickL) && !cfg.buttons.uses(controls::L3) ? cfg.l3_action : 0,
                  click_r = (down & HidNpadButton_StickR) && !cfg.buttons.uses(controls::R3) ? cfg.r3_action : 0;
        const auto clicked = [&](int what) { return click_l == what || click_r == what; };
        bool toggle = share::take_menu_request() || (pm && !pm_before) || clicked(3) || combo == controls::MENU;
        pm_before = pm;
        if (pm) {
            if (hint_end > g_frame) hint_end = (u64)g_frame;  // (they know: the hint goes)
            pm_block = true;
            ++pm_ticks;
            const int left = pm_ticks >= k_tick_hz ? (int)((k_quit_ticks - std::min(pm_ticks, k_quit_ticks) + k_tick_hz - 1) / k_tick_hz) : 0;
            if (left != quit_left) quit_left = left, overlay_dirty = true;
            if (pm_ticks == k_quit_ticks && !quit_requested) {
                LOG("[switch] + and - held 6 s: closing\n");
                quit_requested = true;
            }
        } else {
            pm_ticks = 0;
            if (quit_left) quit_left = 0, overlay_dirty = true;
        }
        if (!(local_held & k_pm)) pm_block = false;
        solo_ticks = (local_held & k_pm) && !pm ? solo_ticks + 1 : 0;
        if (pm_block || (solo_ticks && solo_ticks <= k_solo_ticks)) held &= ~(k_pm & local_held);  // (the receiver's own + and - still pass)

        bool in_menu;
        {
            std::lock_guard<std::mutex> lk(menu_m);
            in_menu = menu_open;
            if (!in_menu && toggle) {
                menu_open = in_menu = true;
                menu_section = S_GENERAL, menu_rows = false, menu_sel = 0, restore_asked = close_asked = false;
                combo_note = nullptr, coins = coins_file = kernel::play_coins();
                overlay_dirty = true;
                down = 0, toggle = false;
            }
        }
#ifdef TORONJA_DESKTOP
        desktop::playing(!in_menu);  // (which keys the buttons have)
#endif
        if (in_menu) {  // the game gets nothing meanwhile
            if (combo_asked >= 0) {  // a new combination: the most buttons held at once, from all let go to all let go again
                static int asked_for = -1;
                static bool ready;
                static u32 most, ticks;
                if (asked_for != combo_asked) asked_for = combo_asked, ready = false, most = ticks = 0;
                ticks++;
                if (!ready) ready = !raw;
                else most |= raw;
                const bool nothing = !most && ticks > 6 * k_tick_hz;  // (6 s with no press: never mind)
                if (nothing || (most && !raw)) {
                    std::lock_guard<std::mutex> lk(menu_m);
                    if (!nothing && controls::combo_ok(most)) cfg.combos.set(asked_for, most);
                    else if (!nothing) combo_note = "Not taken: + with - is this menu's, and neither can be alone here.";
                    asked_for = combo_asked = -1, overlay_dirty = true;
                }
                kernel::hid_extra_pad(0, 0, false, false, false);
                kernel::hid_update(0, 0, 0, false, 0, 0);
                continue;
            }
            if (editor_step(down, held, ls, rs)) {  // (the layouts' editor has the buttons)
                kernel::hid_extra_pad(0, 0, false, false, false);
                kernel::hid_update(0, 0, 0, false, 0, 0);
                continue;
            }
            // up and down held: again and again after 0.4 s (a long list)
            static u32 held_ticks;
            const u64 k_move = HidNpadButton_AnyUp | HidNpadButton_AnyDown;
            held_ticks = held & k_move ? held_ticks + 1 : 0;
            if (held_ticks > 94 && held_ticks % 20 == 0) down |= held & k_move;
            static bool menu_touching;
            HidTouchScreenState mt{};
            const bool touching_now = hidGetTouchScreenStates(&mt, 1) && mt.count > 0, began = touching_now && !menu_touching;
            menu_touching = touching_now;
            if (down || toggle || began) menu_input(down, toggle, began ? (int)mt.touches[0].x : -1, began ? (int)mt.touches[0].y : -1);
            kernel::hid_extra_pad(0, 0, false, false, false);
            kernel::hid_update(0, 0, 0, false, 0, 0);
            continue;
        }
        // R3, unless Controls says otherwise: the next screen layout of the ones the menu's "Layouts on R3" has on (kept when the menu
        // next closes)
        if (clicked(4) || combo == controls::SWAP_SCREENS) {
            layouts::swapped() = !layouts::swapped();
            toast_layout = layout_index.load(), toast_until = g_frame + 150, overlay_dirty = true;
        }
        if (clicked(5) || combo == controls::LID) kernel::lid_set(!kernel::lid_closed()), overlay_dirty = true;
        if (clicked(2) || combo == controls::NEXT_LAYOUT) {
            layout_index = layouts::step_shown(layout_index, 1, r3_layouts), show_picture();
            toast_layout = layout_index.load(), toast_until = g_frame + 150, overlay_dirty = true;
        }

        const bool z_too = !kernel::extra_pad_connected();
        s16 cx = stick_axis(ls.x, 156.0f), cy = stick_axis(ls.y, 156.0f);
        float rx = stick_axis(rs.x, 1000.0f) / 1000.0f, ry = stick_axis(rs.y, 1000.0f) / 1000.0f;

        // the touch screen, where the bottom screen is drawn
        bool touch = false;
        u16 tx = 0, ty = 0;
        const Layout &lay = layouts::at(layout_index);  // (any of its bottom screens takes the touch)
        HidTouchScreenState ts{};
        if (hidGetTouchScreenStates(&ts, 1) && ts.count > 0) {
            const int px = (int)ts.touches[0].x, py = (int)ts.touches[0].y;
            if (int sx, sy; layouts::to_bottom(lay, px, py, &sx, &sy)) touch = true, tx = (u16)sx, ty = (u16)sy;
        }
#ifdef __SWITCH2__
        if (R_SUCCEEDED(mouse_rc)) {
            padPointerUpdate(&mouse, &pad);
            if (int mx, my; mouse.engaged && layouts::to_bottom(lay, mouse.x, mouse.y, &mx, &my)) {
                if (!pointer_on) {  // (the cross shown where it points, for two seconds after it last moved)
                    pointer_x = mx, pointer_y = my, pointer_fx = (float)mx, pointer_fy = (float)my;
                    if (mouse.delta_x || mouse.delta_y || padPointerGetButtons(&mouse)) pointer_until = g_frame + 120;
                }
                if (!touch && (padPointerGetButtons(&mouse) & HidMouseButton_Left)) touch = true, tx = (u16)mx, ty = (u16)my;
            }
        }
#endif
        if (!touch && has_remote && remote.touching) {  // the receiver's touch, in the bottom screen's own pixels
            touch = true;
            tx = (u16)std::min<u32>(remote.tx, 319);
            ty = (u16)std::min<u32>(remote.ty, 239);
        }
        // L3: a pointer on the bottom screen (docked play, or a layout where it's small), as Toronja has it: the left stick moves it (the
        // Circle Pad rests meanwhile), ZR touches where it is. L3 again gives both back to the game.
        if (clicked(1) || combo == controls::POINTER) {
            pointer_on = !pointer_on;
            pointer_until = pointer_on ? ~0ull : 0;
            overlay_dirty = true;
            LOG("[switch] pointer %s\n", pointer_on ? "on" : "off");
        }
        const bool pointer_mode = pointer_on && lay.bottom();
        if (pointer_mode) {
            // 1.5 bottom screens a second at full tilt (this loop runs 234 times a second), slower near the centre for aiming
            // (the right stick unless Controls says the left one: the Circle Pad then stays the game's)
            const HidAnalogStickState &ps = cfg.pointer_stick ? ls : rs;
            const float lx = stick_axis(ps.x, 1000.0f) / 1000.0f, ly = stick_axis(ps.y, 1000.0f) / 1000.0f;
            const float k = 1.5f / 234.0f * (0.35f + 0.65f * std::max(std::fabs(lx), std::fabs(ly)));
            pointer_fx = std::clamp(pointer_fx + lx * 320.0f * k, 0.0f, 319.0f);
            pointer_fy = std::clamp(pointer_fy - ly * 240.0f * k, 0.0f, 239.0f);
            pointer_x = (int)pointer_fx;
            pointer_y = (int)pointer_fy;
            if (cfg.pointer_stick) cx = cy = 0;
            else rx = ry = 0;
            if (!touch && (held & HidNpadButton_ZR)) {
                touch = true;
                tx = (u16)pointer_x.load();
                ty = (u16)pointer_y.load();
            }
            held &= ~(u64)HidNpadButton_ZR;  // (ZR is the touch now, whatever button of the game's it gives)
        }
        // from here on, the buttons are the game's: each from the one the player gave it (the menu's Controls)
        if (cfg.buttons.changed()) held = (held & ~bits_pad((1u << controls::BUTTONS) - 1)) | bits_pad(cfg.buttons.apply(pad_bits(held)));
        const u32 buttons = map_buttons(held, z_too);

        // motion: the 3DS's accelerometer counts about 512 a g, its gyroscope about 14.375 a degree per second
        // (the sensor picked as Toronja's PollMotion does; SevenSixAxis's unnamed values are acceleration then angular velocity, in
        // the same units as SixAxis's: g and turns a second)
        HidSixAxisSensorState ss{};
        bool have = false;
        const u32 styles = padGetStyleSet(&pad);
        if (seven && (styles & HidNpadStyleTag_NpadHandheld)) {
            HidSevenSixAxisSensorState s7{};
            size_t got = 0;
            if (R_SUCCEEDED(hidGetSevenSixAxisSensorStates(&s7, 1, &got)) && got &&
                (s7.unk_x18[0] || s7.unk_x18[1] || s7.unk_x18[2])) {
                ss.acceleration = {s7.unk_x18[0], s7.unk_x18[1], s7.unk_x18[2]};
                ss.angular_velocity = {s7.unk_x18[3], s7.unk_x18[4], s7.unk_x18[5]};
                have = true;
            }
        }
        auto read = [&](int k) { return hidGetSixAxisSensorStates(six[k], &ss, 1) > 0; };
        if (!have) {
            if (styles & HidNpadStyleTag_NpadHandheld) have = read(kHandheld);
            else if (styles & HidNpadStyleTag_NpadFullKey) have = read(kFullKey);
            else if (styles & HidNpadStyleTag_NpadJoyDual) {
                const u32 attr = padGetAttributes(&pad);
                have = ((attr & HidNpadAttribute_IsLeftConnected) && read(kDualLeft)) ||
                       ((attr & HidNpadAttribute_IsRightConnected) && read(kDualRight));
            } else if (styles & HidNpadStyleTag_NpadJoyLeft) have = read(kLeft);
            else if (styles & HidNpadStyleTag_NpadJoyRight) have = read(kRight);
        }
        // The receiver's motion (Toronja Link sends its console's sensor in the same units): whichever console is being moved is the
        // one that aims, and it stays the one while the hands are still for a moment, as Toronja has it (game_share.cpp, 2026-12-09:
        // the motion in the INPUT packet was read past and never used here)
        if (has_remote && remote.has_motion) {
            auto size = [](float x, float y, float z) { return sqrtf(x * x + y * y + z * z); };
            const float there = size(remote.motion[3], remote.motion[4], remote.motion[5]);
            const float here = have ? size(ss.angular_velocity.x, ss.angular_velocity.y, ss.angular_velocity.z) : 0.0f;
            static bool use_remote = false;
            if (there > 0.05f && there > here) {
                if (!use_remote) LOG("[share] motion: the receiver's controller is the one moving\n");
                use_remote = true;
            }
            else if (here > 0.05f && here > there) use_remote = false;
            if (use_remote || !have) {
                ss.acceleration = {remote.motion[0], remote.motion[1], remote.motion[2]};
                ss.angular_velocity = {remote.motion[3], remote.motion[4], remote.motion[5]};
                have = true;
            }
        }
        if (have && (ss.acceleration.x || ss.acceleration.y || ss.acceleration.z)) {
            auto to_s16 = [](float v) { return (s16)std::clamp((int)lroundf(v), -32768, 32767); };
            // The Switch's axes into the 3DS's: one rotation R, the same for both sensors (a = R a', w = R w'), so the gyroscope and the
            // accelerometer's gravity agree (they didn't with pitch alone turned round, and game Z3, which corrects the gyroscope's drift with
            // gravity, pulled the view back to where it started). R = (-x, z, y), a proper rotation, as Toronja (Citra on the Switch,
            // github.com/Olmectron/toronja, src/citra_switch/input.cpp's ToConsoleFrame) has it, where motion works well. The one before,
            // accelerometer (x, -z, -y) and gyroscope (-x, z, y), had gravity the wrong way: left and right turned round (2026-11-22).
            const s16 accel[3] = {to_s16(-ss.acceleration.x * 512), to_s16(ss.acceleration.z * 512), to_s16(ss.acceleration.y * 512)};
            const s16 gyro[3] = {to_s16(-ss.angular_velocity.x * 360 * 14.375f), to_s16(ss.angular_velocity.z * 360 * 14.375f),
                                 to_s16(ss.angular_velocity.y * 360 * 14.375f)};
            kernel::hid_motion(accel, gyro);
        }

        swkbd::Request kb;
        if (!kb_busy && swkbd::pending(&kb) && kb.serial != kb_serial) {
            kb_serial = kb.serial;
            kb_busy = true;
            std::thread(keyboard_thread, kb).detach();
        }

        kernel::hid_extra_pad(rx, ry, (held & HidNpadButton_ZL) != 0, (held & HidNpadButton_ZR) != 0,
                              held & HidNpadButton_R);
        kernel::hid_update(buttons, cx, cy, touch, tx, ty);
        guest_samples++;
        if (!kernel::guest_idle()) guest_busy_samples++;
    }
}

// ---------------------------------------------------------------- the display's beat
// A 3DS shows 59.83 pictures a second and this console's display 60. The VBlanks came by a timer at the first rate, so every 6 s they went
// past one of the display's; and while they were near it, for as long as the moment a picture is ready differs from one to the next (a
// second or so), the display showed some of the pictures twice and others never: a picture that seems to stop and go, with the meter
// at 60 all the while (a racing game, the user, 2026-12-28). So where the display has about 60 a second the VBlanks are its own: each comes a
// moment after one of them, which leaves the picture nearly all of the time until the next. The sound goes as much faster (0.3%), for what
// goes together to stay so.
// The Switch 2's library doesn't tell when the display's come, and vi isn't for its programs: there it is told by when the display lets go
// of a picture, which is as it takes the next (drako3d_next_beat). Windows tells them itself.
namespace beat {
constexpr s64 k_3ds = 16715000, k_after = 1000000;  // ns: between two of a 3DS's; how long after the display's ours comes
static std::atomic<s64> at{0}, period{0};           // ns: when the display's last one was, and between two of them; 0 not known
static std::atomic<u32> count{0}, each{1};
static std::atomic<u32> twice{0}, never{0};         // display's VBlanks that found no new picture, pictures that a later one took the place of
static s64 now() { return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count(); }
#ifdef TORONJA_DESKTOP
static void thread() {
    for (;; svcSleepThread(100000000)) {
        s64 last = 0, per = 0;
        if (!desktop::display_beat(&last, &per)) {
            period = 0;
            continue;
        }
        const s64 n = std::max<s64>(1, (k_3ds + per / 2) / per), whole = per * n;  // (144 a second and the like: no whole number of them is the 3DS's)
        const bool near = whole > 16300000 && whole < 17000000;
        static s64 told;
        if (std::llabs(told - per) > 50000) {
            told = per;
            LOG("[beat] the display shows %.3f pictures a second: %s\n", 1e9 / per, near && cfg.display_beat ? "the game's VBlanks are its own" : "the 3DS's own rate, by a timer");
        }
        at = last, each = (u32)n;
        if (!near) period = 0;
        else if (std::llabs(period - whole) > 2000) period = whole;  // (the sound's rate goes by it: not at every hair's breadth)
    }
}
static void start() { spawn(thread, 64 << 10, 0); }
#else
static double est, per;  // the last one's time and the time between two, both smoothed (a thread wakes late by a different time each time)
static int seen;
static void lost() { period = 0, seen = 0; }
// one of the display's VBlanks came at `t`. guess: about how long between two of them, if some may have gone by unheard; 0: every one is heard
static void heard(double t, double guess) {
    static double first, before;
    static int all;
    if (seen < 40) {  // (a mean first)
        const int n = !seen ? 0 : guess ? (int)std::max(1.0, std::round((t - before) / guess)) : 1;
        if (n > 16) seen = 0;
        if (!seen) first = t, all = 0;
        else all += n;
        before = t;
        if (seen++ < 39) return;
        per = (t - first) / all, est = t;
        each = per < 8500000 && per > 8150000 ? 2 : 1;  // (120 a second, as an emulator's: every second one)
        const bool near = per * each > 16300000 && per * each < 17000000;
        static int told;
        if (told++ < 6)
            LOG("[beat] the display shows %.3f pictures a second: %s\n", 1e9 / per / (guess ? each.load() : 1),
                near && cfg.display_beat ? "the game's VBlanks are its own" : "the 3DS's own rate, by a timer");
        if (!near) seen = 0;
        return;
    }
    const double n = std::max(1.0, std::round((t - est) / per)), late = t - (est + n * per);
    if (n > (guess ? 60 : 8) || std::abs(late) > (guess ? 3000000 : per / 4)) return lost();  // (another display, another mode)
    est += n * per + late * 0.05, per += late * (guess ? 0.00005 : 0.0005);
    at = (s64)est, period = (s64)(per * each);
}
#ifdef __SWITCH2__
extern "C" __attribute__((weak)) int drako3d_next_beat(u64 timeout_ns);  // (third_party/drako3d, dk_swapchain.cpp)
static void thread() {
    if (!drako3d_next_beat) return;
    raise_priority();
    for (;;) {
        // (known: eight looks a second keep it, each from a little before the VBlank it waits for)
        if (const s64 one = period; one && seen >= 40) {
            const s64 next = at + ((now() - at) / one + 7) * one - 1500000;
            svcSleepThread(std::max<s64>(next - now(), 1000000));
        }
        const int r = drako3d_next_beat(50000000);
        if (r > 0) heard((double)now(), 1e9 / 120);  // (the display's rate may be 120 too)
        else if (r < 0) svcSleepThread(20000000);
        if (period && now() - at > 1000000000) lost();  // (no pictures: the console asleep)
    }
}
#else
static void thread() {
    raise_priority();
    ViDisplay display;
    Event event;
    Result rc = viOpenDefaultDisplay(&display);
    if (R_SUCCEEDED(rc)) rc = viGetDisplayVsyncEvent(&display, &event);
    if (R_FAILED(rc)) {
        LOG("[beat] the display's VBlanks can't be heard (%08x): the 3DS's own rate, by a timer\n", rc);
        return;
    }
    for (;;) {
        if (R_FAILED(eventWait(&event, 200000000ull))) {  // (the console asleep, the display off)
            lost();
            continue;
        }
        count++;
        heard((double)now(), 0);
    }
}
#endif
static void start() { spawn(thread, 64 << 10, 0); }
#endif
static s64 used() { return cfg.display_beat ? period.load() : 0; }
// the VBlank after `t` (a time of steady_clock's)
static steady_clock::time_point after(steady_clock::time_point t) {
    const s64 per = used();
    if (!per) return t + nanoseconds(k_3ds);
    s64 off = (duration_cast<nanoseconds>(t.time_since_epoch()).count() - at.load() - k_after) % per;
    if (off > per / 2) off -= per;
    else if (off < -per / 2) off += per;
    return t + nanoseconds(per - std::clamp<s64>(off / 8, -200000, 200000));  // (there within a second, no VBlank far from its time)
}
// a picture was sent to the display
static void shown() {
    static u32 last;
    const u32 n = count / each;
    if (!count) return;  // (only where every VBlank is heard)
    if (!period || !last) {
        last = period ? n : 0;
        return;
    }
    if (n == last) never++;
    else if (n - last < 30) twice += n - last - 1;
    last = n;
}
}  // namespace beat
void switch_sound_rate(double times);  // audio_switch.cpp

// ---------------------------------------------------------------- audio frames
static void audio_thread() {
    raise_priority();
    auto next = steady_clock::now();
    s64 per_seen = 0;
    auto period = nanoseconds(1000000000ll * 160 / 32728);
    for (;;) {
        if (const s64 per = beat::used(); per != per_seen) {
            const double times = per ? (double)beat::k_3ds / (double)per : 1.0;
            per_seen = per, period = nanoseconds((s64)(1000000000.0 * 160 / 32728 / times));
            switch_sound_rate(times);
        }
        next += period;
        std::this_thread::sleep_until(next);
        // a long stall isn't made up for, or this thread takes all the time from the game until it has caught up
        if (steady_clock::now() - next > period * 8) next = steady_clock::now();
        kernel::dsp_tick();
    }
}

// ---------------------------------------------------------------- presenting
// One 3DS screen out of guest memory into RGBA (libnx's RGBA8 order), width x 240. The LCD's framebuffer is stored a column at a time,
// bottom to top.
static void screen_pixels(const kernel::FramebufferInfo &f, int width, u32 *out) {
    const int height = 240;
    const u32 fmt = f.format & 7;
    const int bpp = fmt == 0 ? 4 : fmt == 1 ? 3 : 2;
    const u32 stride = f.stride ? f.stride : 240 * bpp;
    const u8 *base = f.valid && f.addr_left ? gptr(f.addr_left) : nullptr;
    if (!base) {
        std::fill(out, out + width * height, RGBA8_MAXALPHA(0, 0, 0));
        return;
    }
    for (int x = 0; x < width; x++) {
        const u8 *col = base + (size_t)x * stride;
        for (int y = 0; y < height; y++) {
            const u8 *q = col + (size_t)(height - 1 - y) * bpp;
            const u16 v = (u16)(q[0] | (q[1] << 8));
            u32 r, g, b;
            switch (fmt) {
            case 0: r = q[3]; g = q[2]; b = q[1]; break;
            case 1: r = q[2]; g = q[1]; b = q[0]; break;
            case 2: r = ((v >> 11) & 31) * 255 / 31; g = ((v >> 5) & 63) * 255 / 63; b = (v & 31) * 255 / 31; break;
            case 3: r = ((v >> 11) & 31) * 255 / 31; g = ((v >> 6) & 31) * 255 / 31; b = ((v >> 1) & 31) * 255 / 31; break;
            default: r = ((v >> 12) & 15) * 17; g = ((v >> 8) & 15) * 17; b = ((v >> 4) & 15) * 17; break;
            }
            out[y * width + x] = RGBA8_MAXALPHA(r, g, b);
        }
    }
}

// nearest-neighbour scaling of a src_w x 240 picture into r
// (opacity, per cent: under 100 the screen is mixed with what the picture already has there)
static void blit(const u32 *src, int src_w, const Rect &r, u32 *fb, u32 fb_stride, int opacity = 100, int turn = 0) {
    if (r.w <= 0) return;
    if (turn & 3) {  // a turned screen (a layout for the console held upright): each pixel through the turn, nearest
        const layouts::Item it{0, r, opacity, turn};
        const u32 a = (u32)opacity * 256 / 100, ia = 256 - a;
        for (int y = 0; y < r.h; y++) {
            u32 *dst = fb + (size_t)(r.y + y) * fb_stride + r.x;
            for (int x = 0; x < r.w; x++) {
                int sx, sy;
                it.to_screen(r.x + x, r.y + y, src_w, 240, &sx, &sy);
                const u32 s = src[sy * src_w + sx], d = dst[x];
                if (opacity >= 100) {
                    dst[x] = s;
                } else {
                    const u32 rb = (((s & 0xff00ff) * a + (d & 0xff00ff) * ia) >> 8) & 0xff00ff;
                    const u32 g = (((s & 0x00ff00) * a + (d & 0x00ff00) * ia) >> 8) & 0x00ff00;
                    dst[x] = rb | g | 0xff000000u;
                }
            }
        }
        return;
    }
    static std::vector<int> xs;
    xs.resize(r.w);
    for (int i = 0; i < r.w; i++) xs[i] = i * src_w / r.w;
    const u32 a = (u32)opacity * 256 / 100, ia = 256 - a;
    for (int y = 0; y < r.h; y++) {
        const u32 *row = src + (y * 240 / r.h) * src_w;
        u32 *dst = fb + (size_t)(r.y + y) * fb_stride + r.x;
        if (opacity >= 100) {
            for (int x = 0; x < r.w; x++) dst[x] = row[xs[x]];
        } else {
            for (int x = 0; x < r.w; x++) {  // (red and blue together, green apart: two multiplies a pixel)
                const u32 s = row[xs[x]], d = dst[x];
                const u32 rb = (((s & 0xff00ff) * a + (d & 0xff00ff) * ia) >> 8) & 0xff00ff;
                const u32 g = (((s & 0x00ff00) * a + (d & 0x00ff00) * ia) >> 8) & 0x00ff00;
                dst[x] = rb | g | 0xff000000u;
            }
        }
    }
}

// which layout is shown, and in which shape: a number for the pictures to know that it changed
static int layout_look() {
    return layout_index | layouts::shape(0) << 8 | layouts::shape(1) << 10 | (int)layouts::swapped() << 12 | (int)layouts::bottom_wider() << 13;
}
static std::atomic<u64> presented{0};  // frames handed to the screen (the watchdog's count)
static u32 held_swaps;                 // the game's frame picture 3 is (gl_fps60_hold), by its number
static std::mutex present_m;
static std::condition_variable present_cv;
static bool present_due;

static Framebuffer present_fb;
static void present_thread() {
    NWindow *win = nwindowGetDefault();
    Framebuffer &fb = present_fb;
    framebufferCreate(&fb, win, 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&fb);
    static u32 top[400 * 240], bottom[320 * 240];
    int last_layout = -1, clears = 0, marked = 0;  // marked: buffers that may still have words over them, outside the game's screens
    u64 last_key = ~0ull;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(present_m);
            present_cv.wait(lk, [] { return present_due; });
            present_due = false;
        }
        // Only when there's something new: a buffer the game swapped in, a new layout, the pointer. The game draws 15-30 frames a second;
        // converting and scaling both screens at every VBlank took most of a core for nothing. The screen keeps the last frame meanwhile.
        const bool pointer_on = g_frame < pointer_until;
        const u64 key = (u64)(kernel::gsp_swaps(0) & 0xffffff) | (u64)(kernel::gsp_swaps(1) & 0xffffff) << 24 | (u64)layout_index.load() << 48 |
                        (pointer_on ? (u64)(1 + pointer_x * 240 + pointer_y) << 52 : 0);
        // (and at least every 6 VBlanks: a game that draws into the buffer it shows never swaps)
        static u64 last_drawn;
        if (key == last_key && !clears && layout_look() == last_layout && g_frame - last_drawn < 6) continue;
        last_key = key;
        last_drawn = g_frame;
        u32 stride = 0;
        u32 *px = (u32 *)framebufferBegin(&fb, &stride);  // waits for a free buffer: VSync
        stride /= 4;
        const int li = layout_index;
        if (const int look = layout_look(); look != last_layout) {
            last_layout = look;
            clears = 2;  // both buffers
        }
        const bool cleared = clears != 0;
        if (clears) {
            clears--;
            for (u32 y = 0; y < 720; y++) std::fill(px + y * stride, px + y * stride + 1280, RGBA8_MAXALPHA(0, 0, 0));
        }
        const Layout &lay = layouts::at(li);
        bool has[2] = {false, false}, mixed = false;
        for (const layouts::Item &it : lay.items) has[it.screen] = true, mixed |= it.opacity < 100;
        // (a screen less than opaque is mixed with the picture under it: that must be this frame's, not the buffer's last)
        if ((mixed || marked) && !cleared)
            for (u32 y = 0; y < 720; y++) std::fill(px + y * stride, px + y * stride + 1280, RGBA8_MAXALPHA(0, 0, 0));
        if (has[0]) screen_pixels(kernel::gsp_framebuffer(0), 400, top);
        if (has[1]) {
            screen_pixels(kernel::gsp_framebuffer(1), 320, bottom);
            if (g_frame < pointer_until) {  // a small cross where the pointer is
                const int cx = pointer_x, cy = pointer_y;
                for (int d = -4; d <= 4; d++) {
                    if (cx + d >= 0 && cx + d < 320) bottom[cy * 320 + cx + d] = RGBA8_MAXALPHA(255, 40, 40);
                    if (cy + d >= 0 && cy + d < 240) bottom[(cy + d) * 320 + cx] = RGBA8_MAXALPHA(255, 40, 40);
                }
            }
        }
        const picture::Picture *around = lay.picture.empty() ? nullptr : picture::shown();
        if (around && around->name == lay.picture && !lay.front) blend_picture(around->px.data(), px, stride);
        for (const layouts::Item &it : lay.items) blit(it.screen ? bottom : top, it.screen ? 320 : 400, it.r, px, stride, it.opacity, it.turn);
        if (around && around->name == lay.picture && lay.front) blend_picture(around->px.data(), px, stride);
        overlay_tick();
        if (overlay_visible()) blend_overlay(px, stride), marked = 2;
        else if (marked) marked--;
        framebufferEnd(&fb);
        presented++;
    }
}

// The same with the GPU renderer, on the GPU thread: gl_backend.cpp draws each screen from the GPU's image of it, or converts guest
// memory when the game made the screen itself (screen_pixels)
namespace gpu {
void gl_present(const kernel::FramebufferInfo *fb, const int (*rects)[7], int nrects, const int *widths,
                void (*cpu_pixels)(const kernel::FramebufferInfo &, int, u32 *), const int *cross, const u32 *overlay, u32 overlay_version);
bool metal_active();
}
static std::atomic<bool> gl_present_due{false};
static std::atomic<u64> vblank_ns{0};  // when the last VBlank came
// In-between pictures at 120 a second: one more picture half a VBlank after the first (0 to 2 gl_fps60_blend's, -1 the game's own)
static bool half_due;  // (the GPU thread's)
static int half_slot;
static u32 present_ov_version;
constexpr u64 k_half_vblank = 8357500;  // ns
static nanoseconds gpu_wait() {
    if (!half_due) return milliseconds(2);
    const s64 left = (s64)(vblank_ns + k_half_vblank) - (s64)armTicksToNs(armGetSystemTick());
    return nanoseconds(std::clamp<s64>(left, 0, 2000000));
}
#ifdef __SWITCH2__
// The display at 120 Hz while the option asks for it: where the system and the display allow it (the handheld screen). True: it is at it
static bool display_120(bool want) {
    static bool asked;
    static u32 interval_was;
    NWindow *nw = nwindowGetDefault();
    if (want != asked) {
        asked = want;
        if (want) interval_was = nw->swap_interval;
        const Result rc = want ? nwindowSetFrameRates(nw, 0, 0, true) : nwindowSetSwapInterval(nw, interval_was);
        LOG("[fps60] 120 Hz %s (%08x)\n", want ? "asked for" : "no longer asked for", rc);
    }
    if (!want) return false;
    u16 num = 0, den = 0;
    const bool is = R_SUCCEEDED(nwindowGetPresentInterval(nw, &num, &den)) && num && den >= 100u * num;
    static int told = -1;
    if (is != told) told = is, LOG("[fps60] the display shows a picture every %u/%u s\n", num, den);
    return is;
}
#else
static bool display_120(bool) { return false; }
#endif

// the screens as they are now, or with one of the 60 fps option's pictures on the top one (slot)
static void gl_present_now(int slot) {
    const bool pointer_on = g_frame < pointer_until;
    const kernel::FramebufferInfo fb[2] = {kernel::gsp_framebuffer(0), kernel::gsp_framebuffer(1)};
    layouts::bottom_wider() = gpu::gl_bottom_wider(fb[1].addr_left) > 1.01f;
    const Layout &lay = layouts::at(layout_index);
    int rects[layouts::MAX_ITEMS][7], nrects = 0;  // each: the screen, where it goes, its opacity in per cent, its quarter turns
    for (const layouts::Item &it : lay.items)
        if (nrects < layouts::MAX_ITEMS) {
            const int r[7] = {it.screen, it.r.x, it.r.y, it.r.w, it.r.h, it.opacity, it.turn};
            memcpy(rects[nrects++], r, sizeof r);
        }
    const int widths[2] = {400, 320};
    int cross[2];
    const layouts::Item *b = pointer_on ? lay.bottom() : nullptr;
    if (b) layouts::from_bottom(lay, *b, pointer_x, pointer_y, &cross[0], &cross[1]);
    {  // the picture's name: the frame of the game it is, or the made one before that frame (picture 3: the frame kept last)
        static u64 shown = ~0ull;
        const u64 sw = kernel::gsp_swaps(0), id = slot < 0 ? sw << 2 : slot == 3 ? (u64)held_swaps << 2 : sw << 2 | (u64)(slot + 1);
        if (id != shown) shown = id, top_pictures++;
    }
    gpu::gl_fps60_show(slot);
    gpu::gl_overlay_bounds(ov_x0, ov_y0, ov_x1, ov_y1);
    const picture::Picture *around = lay.picture.empty() ? nullptr : picture::shown();
    if (around && around->name != lay.picture) around = nullptr;
    gpu::gl_set_picture(around ? around->px.data() : nullptr, around ? around->serial : 0, lay.front);
    gpu::gl_present(fb, rects, nrects, widths, screen_pixels, b ? cross : nullptr, overlay_visible() ? overlay_px : nullptr, present_ov_version);
    beat::shown();
    presented++;
}

// The 60 fps option (cfg.fps60), at each VBlank: what the top screen shows now.
// 1: at the VBlank where a game holding a steady 30 shows a new frame, the picture halfway from its last one goes first and the game's own
//    at the next VBlank, which is presented though nothing changed. Steady: the last 8 frames each came 2 VBlanks after the one before;
//    anything else (a drop, a load, 60 fps) shows the game's frames as they come, and the option waits for 8 steady frames again.
// 2: every frame is shown a VBlank after it came. So when a VBlank went by without one, the next frame is known by the time there is
//    nothing to show, and the picture halfway fills the gap. A game at a steady 30 gets the same as with 1. Where the GPU or this thread
//    is what holds the game back, drawing more would only make it worse: then as 1.
// 3: with the display at 120 Hz, a frame of a 60 fps game has the picture halfway first and itself half a VBlank later; of a steady 30,
//    pictures at 1/4, 1/2 and 3/4, then itself. With the display at 60 Hz, as 2.
// 4, 5: thirty_plan's, below.
static bool top_held;    // picture 3 is the last frame that came
struct TopPlan {
    int slot = -1;       // the picture to show (-1: the game's own)
    bool force = false;  // shown though nothing else changed
    bool hold = false;   // the new frame kept after this one is shown
    bool skip = false;   // nothing is shown at this VBlank, whatever changed
};

// Modes 4 and 5: a picture every 2 VBlanks, 30 a second, from a game that makes fewer. Each frame that comes is played from the one
// before it to itself over the time the game takes to make one (the mean of its last ones), so what is seen moves evenly: at each
// picture's VBlank, the point of the way the game's motion is at then. Always one of the game's frames late. At a steady 30 that point is
// each time the frame before, and nothing is made: the pictures keep in step with the game's frames for that.
// Mode 4 (always false) is for a 30 fps game that misses one now and then; mode 5 for any down to a frame every 8 VBlanks, at most three
// pictures made for each.
static TopPlan thirty_plan(u32 top_vaddr, bool always) {
    static u32 seen_swaps;
    static u64 seen_at, next_picture, last_gap;
    static float pace;                                  // VBlanks the game takes for a frame; 0: not played so now
    static struct { u64 at; int slot; } queue[4];
    static int queued;
    static bool playing;                                // the last frame that came isn't on the screen yet
    static u32 made;
    static u64 last_log;
    TopPlan p;
    const u32 sw = kernel::gsp_swaps(0);
    const u64 now = g_frame;
    bool due = now >= next_picture;
    if (sw != seen_swaps) {
        const bool next = sw == seen_swaps + 1;
        const u64 gap = now - seen_at;
        seen_swaps = sw, seen_at = now;
        queued = 0;
        u32 a, c;
        if (!next || gap < 2 || gap > (always ? 8 : 4) || (!always && (gpu::gl_gpu_limited(&a, &c) || gpu::gl_cpu_limited(&a, &c) == 2))) {
            // over 30 a second, or no pace to keep (a load, a pause): as they come, from the next one on played again
            pace = 0, last_gap = 0, playing = false;
            next_picture = now + 2;
            p.hold = gap >= 2;
            if (!p.hold) top_held = false;
            return p;
        }
        pace = !pace || gap == last_gap ? (float)gap : std::max(2.0f, (pace + (float)gap) / 2);
        if (gap == 2 && last_gap == 2 && !due) due = true;  // (the pictures in step with the game's frames)
        last_gap = gap;
        int slots = 0;
        bool before = false;  // the frame before is what this VBlank shows
        for (u64 at = due ? now : next_picture;; at += 2) {
            const float t = (float)(at - now) / pace;
            if (t >= 0.95f) break;
            if (t < 0.05f) {
                before = top_held;
                if (!before) break;  // (it isn't kept: the new one at once)
            } else if (slots < 3 && gpu::gl_fps60_blend(top_vaddr, t, slots)) {
                queue[queued++] = {at, slots++};
                made++;
            } else {
                break;
            }
        }
        if (now >= last_log + 600) {
            if (made) LOG("[fps60] last 10 s: %u pictures made to keep 30 a second\n", made);
            last_log = now, made = 0;
        }
        p.hold = true;
        playing = true;
        if (!due) {
            p.skip = true;  // (what is on the screen stays until its time is up: the pictures it may be were just made again)
            return p;
        }
        next_picture = now + 2;
        p.force = true;
        if (before) p.slot = 3;
        else if (queued && queue[0].at == now) p.slot = queue[0].slot;
        else playing = false;
        return p;
    }
    if (!playing) return p;
    if (!due) {
        p.skip = true;
        return p;
    }
    next_picture = now + 2;
    p.force = true;
    int at = -1;
    for (int i = 0; i < queued; i++)
        if (queue[i].at <= now + 1 && queue[i].at + 2 > now) at = i;
    if (at >= 0) p.slot = queue[at].slot;
    else playing = false;  // (the frame itself)
    return p;
}

static TopPlan plan_top(u32 top_vaddr) {
    static u32 seen_swaps;
    static u64 seen_at;
    static int steady;
    static bool was_steady;
    static bool real_due;           // the game's own frame is still to be shown
    static bool three_quarters;     // mode 3: picture 2 is to be shown at the next VBlank, the frame itself half a VBlank later
    TopPlan p;
    half_due = false;
    const int asked = cfg.gl ? cfg.fps60 : 0;
    const bool at_120 = display_120(asked == 3);
    if (!asked) {
        steady = 0, real_due = was_steady = top_held = three_quarters = false;
        return p;
    }
    if (asked >= 4) {
        steady = 0, real_due = was_steady = three_quarters = false;
        return thirty_plan(top_vaddr, asked == 5);
    }
    u32 a, c;
    const int mode = asked > 1 && (gpu::gl_gpu_limited(&a, &c) || gpu::gl_cpu_limited(&a, &c) == 2) ? 1 : asked;
    const u32 sw = kernel::gsp_swaps(0);
    if (sw != seen_swaps) {
        const bool next = sw == seen_swaps + 1;
        const u64 gap = g_frame - seen_at;
        steady = next && gap == 2 ? std::min(steady + 1, 100) : 0;
        seen_swaps = sw, seen_at = g_frame;
        if ((steady >= 8) != was_steady) {
            was_steady = steady >= 8;
            static u32 told;
            if (told < 20) told++, LOG("[fps60] the game %s a steady 30 fps (VBlank %llu)\n", was_steady ? "holds" : "left", (unsigned long long)g_frame);
        }
        real_due = three_quarters = false;
        if (mode == 3 && at_120) {
            top_held = false;
            if (was_steady && gpu::gl_fps60_blend(top_vaddr, 0.25f, 0)) {
                p.slot = 0, p.force = true;
                half_due = gpu::gl_fps60_blend(top_vaddr, 0.5f, 1), half_slot = 1;
                three_quarters = gpu::gl_fps60_blend(top_vaddr, 0.75f, 2);
                real_due = !three_quarters;
            } else if (!was_steady && next && gap <= 3 && gpu::gl_fps60_blend(top_vaddr, 0.5f, 0)) {
                p.slot = 0, p.force = true;
                half_due = true, half_slot = -1;
            }
        } else if (mode >= 2) {
            const bool fill = next && (gap == 2 || gap == 3) && gpu::gl_fps60_blend(top_vaddr, 0.5f, 0);
            if (fill) p.slot = 0, p.force = true;
            else if (top_held) p.slot = 3, p.force = true;  // the frame that came at the last VBlank (or is on the screen still)
            p.hold = true;
            real_due = fill || top_held;  // (with neither, the new frame is shown at once)
            static u32 fills;
            static u64 last_log;
            fills += fill && !was_steady;
            if (g_frame >= last_log + 600) {
                if (fills) LOG("[fps60] last 10 s: %u missed frames filled\n", fills);
                last_log = g_frame, fills = 0;
            }
        } else {
            top_held = false;
            if (was_steady && gpu::gl_fps60_blend(top_vaddr, 0.5f, 0)) p.slot = 0, p.force = real_due = true;
        }
    } else if (three_quarters) {
        three_quarters = false;
        p.slot = 2, p.force = true;
        half_due = true, half_slot = -1;
    } else if (real_due) {
        real_due = false;
        p.force = true;
    }
    return p;
}

static void gl_present_if_due() {
    if (!gl_present_due.exchange(false)) {
        if (half_due && armTicksToNs(armGetSystemTick()) >= vblank_ns + k_half_vblank) {
            half_due = false;
            gl_present_now(half_slot);
        }
        return;
    }
    trace::Timer whole(trace::PRESENT);
    // (the frame rate stayed as the menu last left it: overlay_tick cleared the flag this read, so the new picture was never uploaded)
    {
        trace::Timer t(trace::STEP, trace::S_OVERLAY);
        if (overlay_tick()) present_ov_version++;
    }
    {
        trace::Timer t(trace::STEP, trace::S_MENU);
        std::lock_guard<std::mutex> lk(menu_m);
        gpu::gl_menu_open(menu_open);
    }
    const bool pointer_on = g_frame < pointer_until;
    const u64 key = (u64)(kernel::gsp_swaps(0) & 0xffffff) | (u64)(kernel::gsp_swaps(1) & 0xffffff) << 24 | (u64)layout_index.load() << 48 |
                    (pointer_on ? (u64)(1 + pointer_x * 240 + pointer_y) << 52 : 0);
    static u64 last_key = ~0ull, last_drawn;
    static u32 last_ov = ~0u;
    static int last_look = -1;
    const kernel::FramebufferInfo top = kernel::gsp_framebuffer(0);
    const u32 top_vaddr = top.valid ? top.addr_left : 0;
    const TopPlan plan = top_vaddr ? plan_top(top_vaddr) : TopPlan{};
    auto hold = [&] {
        if (plan.hold) top_held = gpu::gl_fps60_hold(top_vaddr), held_swaps = kernel::gsp_swaps(0);
    };
    if (plan.skip) return hold();
    if (!plan.force && !plan.hold && key == last_key && layout_look() == last_look && present_ov_version == last_ov && g_frame - last_drawn < 6) return;
    last_key = key, last_look = layout_look();
    last_ov = present_ov_version;
    last_drawn = g_frame;
    gl_present_now(plan.slot);
    hold();
}

// ---------------------------------------------------------------- errors
// A fatal error shows the console's own error dialog, with the message and where the log is
static void show_fatal(const char *msg) {
    ErrorApplicationConfig c;
    const std::string full = std::string(msg) + (kernel::g_missing_shared_font ? "\nThe game asked for the 3DS's shared font, which isn't on " THE_CARD ": it is copied from your own 3DS (3ds-nx/system_archives)." : "") + "\nLog: " + kernel::save_root() + "/log.txt";
    if (R_SUCCEEDED(errorApplicationCreate(&c, "The game stopped.", full.c_str()))) errorApplicationShow(&c);
    // Then the process ends here, with no cleanup: rt_fatal's _exit from a guest thread ran libnx's exit, whose HID cleanup (the main
    // thread still reading the pads) aborted with ShouldNotHappen, a crash report and Atmosphere's 2345-0048 instead of the message
    // (2026-12-12). The log is already on the card (rt_fatal syncs it).
    svcExitProcess();
}

// before the game is loaded: the console's text screen, until + is pressed
// back: nothing of the game is up yet, so any button goes to the menu that started this, when there is one
[[noreturn]] static void early_error(const char *msg, bool back = false) {
#ifdef TORONJA_DESKTOP
    desktop::message(msg);
    desktop::again(false);
#endif
    consoleInit(nullptr);
    PadState pad;
    padInitializeAny(&pad);
#ifdef RECOMP_UNIVERSAL
    const char *const who = "Toronja Loader";
#else
    const char *const who = "3ds-nx";
#endif
    printf("\n  %s\n\n  %s\n\n  %s\n", who, msg, back ? "Any button goes back." : "Press + to leave.");
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & (back ? ~0ull : (u64)HidNpadButton_Plus)) break;
        consoleUpdate(nullptr);
    }
    consoleExit(nullptr);
    if (back) __nx_applet_exit_mode = 0;
    exit(back ? 0 : 1);
}

// What shows more of the game in a 16:9 top screen. A patch that can be turned on and off (direct::Title::switching): its words in the
// game's memory are the patch's while the layout chosen is one with a 16:9 top screen, or "Aspect ratio" asks for the wider view, and the
// game's own otherwise; the translated code reads them each time. With no patch, and the wider view asked for: the GPU's side (widen_of)
struct WideWordNow {
    u32 at, off, on;
};
static std::vector<WideWordNow> wide_words;
static void wide_follow_layout() {
    static int applied = -1;
    const int l = layout_index;
    gpu::bottom_room = layouts::shape(1) == aspect::WIDER && gpu::metal_active() ? layouts::bottom_room(l) : 1.0f;
    const bool wider = layouts::shape(0) == aspect::WIDER && !layouts::game_wide() && l >= 0 && l < layouts::count() && layouts::wide(layouts::at(l));
    if (wide_words.empty()) {
        if (gpu::widen_on.exchange(wider) != wider) LOG("[wide] more of the 3D scenes at the sides: %s (layout %d)\n", wider ? "on" : "off", l);
        return;
    }
    bool on = wider;
    if (l >= 0 && l < layouts::count())
        for (const layouts::Item &it : layouts::at(l).items) on = on || (it.screen == 0 && it.wide);
    if ((int)on == applied) return;
    const bool running = applied >= 0;  // (the first time is before the game has run anything)
    applied = on;
    for (const WideWordNow &w : wide_words) {
        const u32 v = on ? w.on : w.off;
        memcpy(gptr(w.at), &v, 4);
    }
    // The games read the screen's proportions once, when they make a camera, and keep them in it (seen in two of them, 2026-12-17: the
    // number goes from the code straight into the object), so a camera made before the change would stay as it was. The proportions
    // themselves, 400:240 and 16:9, are numbers nothing else is likely to hold: every copy of the one in the game's data and heaps
    // becomes the other. Only when the patch changes that number; its other numbers (a width of 400, say) are too common to look
    // for, and wait for the game to read them again.
    constexpr u32 k_5_3 = 0x3fd55555, k_16_9 = 0x3fe38e39;
    u32 changed = 0;
    bool ratio = false;
    for (const WideWordNow &w : wide_words) ratio = ratio || (w.off == k_5_3 && w.on == k_16_9);
    if (running && ratio) {
        const u32 from = on ? k_5_3 : k_16_9, to = on ? k_16_9 : k_5_3;
        for (const auto &r : kernel::writable_ranges()) {
            const u32 lo = (r.first + 3) & ~3u;
            if (r.second <= lo + 4 || r.second > 0x20000000u) continue;  // (rt.h's gaddr: only below that is memory laid out as it is)
            u32 *p = (u32 *)gptr(lo);
            for (u32 n = (r.second - lo) / 4, k = 0; k < n; k++)
                // (0x3fd55555 is also the top half of the double 1/3: not that one)
                if (p[k] == from && !(from == k_5_3 && k && p[k - 1] == 0x55555555)) p[k] = to, changed++;
        }
    }
    LOG("[wide] the 16:9 patch is %s (layout %d)%s\n", on ? "on" : "off", l,
        running && ratio ? (", " + std::to_string(changed) + " kept proportions changed").c_str() : "");
}
#ifdef RECOMP_UNIVERSAL
// The game the runtime is going to play: where its RomFS, its update's and its add-on content's are, and its mods
static void use_title(const direct::Title &t) {
    universal_game = t.dir.substr(t.dir.rfind('/') + 1);
    g_game.romfs_file = t.romfs.file, g_game.romfs_at = t.romfs.at, g_game.romfs_size = t.romfs.size;
    for (const direct::Part &p : t.parts) g_game.parts[p.name] = {p.place.file, p.place.at, p.place.size};
    const auto list = [](const char *name, const std::vector<std::string> &v) {
        std::string all;
        for (const std::string &x : v) all += (all.empty() ? "" : ";") + x;
        if (!all.empty()) setenv(name, all.c_str(), 1);
    };
    list("RECOMP_MOD_ROOTS", t.mod_roots), list("RECOMP_TEXTURE_ROOTS", t.texture_roots);
    setenv("RECOMP_CODE_PATCHED", "1", 1);  // (the mods' code is in code.bin already: direct::prepare)
    layouts::patched_wide() = t.wide;
    for (size_t k = 0; k < t.switching.size(); k++) wide_words.push_back({t.switching[k].at, t.switching_off[k], t.switching[k].other});
    LOG("[title] %s: %s; %zu parts in place\n", universal_game.c_str(), t.say.c_str(), t.parts.size());
}
#endif

// ---------------------------------------------------------------- the watchdog: what the game is doing, in the log
// Every 2 s a line of counters; every 10 s, and whenever no frame has been presented for a while, where each guest thread is. A hang shows
// in log.txt without a debugger: the log is flushed line by line, so it survives closing the game from the HOME menu.
extern "C" void switch_reap_threads();  // stubs.cpp: frees detached threads that have ended
u32 switch_audio_underruns();           // audio_switch.cpp: buffers that ran out of sound, since the last call

// Where the watchdog is (watch_stage) and how many rounds it has made (watch_beat), for hang_thread
static std::atomic<int> watch_stage{0};
static std::atomic<u64> watch_beat{0};
static const char *const k_watch_stages[] = {"sleeping", "freeing ended threads", "checking the spare memory", "the counters line",
                                             "the clocks line", "the threads list (takes the kernel lock)"};

// A watchdog that stops is a hang the log can't show (game P game P's log ended mid-game, 2026-11-22: the watchdog's next line never
// came). This thread takes no lock: after 8 s without a round of the watchdog's it writes sdmc:/3ds-nx/hang.txt itself, with where the
// watchdog stopped, who holds the kernel's and the log's locks, and each guest thread's state; once a hang, again if another comes.
static void hang_thread() {
    u64 last = 0, same = 0;
    bool reported = false;
    for (;;) {
        std::this_thread::sleep_for(seconds(1));
        const u64 b = watch_beat.load();
        if (b != last) {
            last = b, same = 0, reported = false;
            continue;
        }
        if (++same < 8 || reported) continue;
        reported = true;
        static char text[16384];
        const int st = watch_stage.load();
        int at = snprintf(text, sizeof text, "3ds-nx hang report: the watchdog has made no round for %llu s, stopped at: %s\n"
                          "game VBlanks %llu, frames presented %llu; the log's lock: %s\n", (unsigned long long)same,
                          st >= 0 && st < 6 ? k_watch_stages[st] : "?", (unsigned long long)g_frame,
                          (unsigned long long)presented.load(), rt_log_busy() ? "held" : "free");
        if (at > 0 && at < (int)sizeof text) kernel::describe_hang(text + at, sizeof text - at);
        if (FILE *f = fopen(CARD "/3ds-nx/hang.txt", "w")) {
            fputs(text, f);
            fflush(f);
            fsync(fileno(f));
            fclose(f);
        }
    }
}

static void watchdog_thread() {
    u64 last_frame = 0, last_lists = 0, last_presented = 0;
    u32 last_swaps = 0;
    for (u32 tick = 1;; tick++) {
        watch_stage = 0;
        watch_beat++;
        std::this_thread::sleep_for(seconds(2));
        watch_stage = 1;
        switch_reap_threads();
        watch_stage = 2;
        {  // the game's accesses above its 512 MB (cpu.h's GADDR) land in g_mem's spare 32 KB: reported, then cleared
            static int reported;
            u64 *spare = (u64 *)(g_mem + 0x20000000u);
            for (u32 i = 0; i < 0x8010 / 8; i++)
                if (spare[i]) {
                    if (reported++ < 8)
                        LOG("[watch] the game wrote above its memory (0x20000000 or more): at spare +%x, %016llx\n", i * 8,
                            (unsigned long long)spare[i]);
                    memset(spare, 0, 0x8010);
                    break;
                }
        }
        watch_stage = 3;
        const u64 f = g_frame, l = kernel::gx_stats.cmdlists, p = presented;
        static u64 busy_seen;
        static u32 gs_seen, gb_seen;
        const u64 busy_all = gpu_busy_ns.load(), busy = busy_all - busy_seen;
        const u32 gs_all = guest_samples.load(), gb_all = guest_busy_samples.load(), gs = gs_all - gs_seen, gb = gb_all - gb_seen;
        busy_seen = busy_all, gs_seen = gs_all, gb_seen = gb_all;
        // (the normal level: these two every 10 s, and any 2 s under 20 frames a second; detailed: every 2 s)
        const double game_fps = (kernel::gsp_swaps(0) - last_swaps) / 2.0;
        if (rt_log_level() >= LOG_DETAILED || tick % 5 == 0 || game_fps < 20) {
            LOG("[watch] %us: game frames %.1f/s, GPU thread busy %u%%, guest threads busy %u%%, audio underruns %u; VBlanks that waited for a frame %u, in vain %u\n",
                tick * 2, game_fps, (u32)(busy / 20000000), gs ? gb * 100 / gs : 0, switch_audio_underruns(), frames_awaited.exchange(0), frames_lost.exchange(0));
            LOG("[watch] %us: VBlanks %llu (+%llu), GPU lists %llu (+%llu), transfers %llu, presented %llu (+%llu), swaps %u/%u\n", tick * 2,
                (unsigned long long)f, (unsigned long long)(f - last_frame), (unsigned long long)l, (unsigned long long)(l - last_lists),
                (unsigned long long)kernel::gx_stats.transfers, (unsigned long long)p, (unsigned long long)(p - last_presented),
                kernel::gsp_swaps(0), kernel::gsp_swaps(1));
            if (beat::period) LOG("[watch] %us: the display's VBlanks with no new picture %u, pictures never shown %u\n", tick * 2, beat::twice.exchange(0), beat::never.exchange(0));
            if (const u32 us = stats_slowest_us.exchange(0); us > 5000) LOG("[watch] %us: the system took %.1f ms to tell its clocks and loads\n", tick * 2, us / 1000.0);
        }
        {  // what the game read from its RomFS, and how long the reads waited to take a 3DS's time (Advanced > Loads), when it read
            static u64 bytes_seen, waited_seen;
            u64 bytes, waited;
            kernel::fs_romfs_stats(bytes, waited);
            if (bytes != bytes_seen && (rt_log_level() >= LOG_DETAILED || tick % 5 == 0))
                LOG("[watch] %us: RomFS read %.1f MB (+%.1f), reads held to a 3DS's pace %.1f s (+%.2f), loads level %d\n", tick * 2,
                    bytes / 1048576.0, (bytes - bytes_seen) / 1048576.0, waited / 1e9, (waited - waited_seen) / 1e9, cfg.fast_loads),
                    bytes_seen = bytes, waited_seen = waited;
        }
        last_swaps = kernel::gsp_swaps(0);
        clocks::tick();  // (this game's clocks, asked for again where the console changed them)
        watch_stage = 4;
        if (tick % 5 == 0) {  // the console's clocks, heat and charge, every 10 s: game Z3 drawing twice as slowly after 13 minutes (2026-11-22)
            static bool opened;
            static bool ts_ok, psm_ok;
            if (!opened) {
                opened = true;
                ts_ok = R_SUCCEEDED(tsInitialize());
                psm_ok = R_SUCCEEDED(psmInitialize());
            }
            u32 hz[3] = {};
            console_clocks(hz);  // (the menu's advice reads them there too)
            s32 soc = 0, pcb = 0;
            if (ts_ok) tsGetTemperature(TsLocation_External, &soc), tsGetTemperature(TsLocation_Internal, &pcb);
            u32 charge = 0;
            if (psm_ok) psmGetBatteryChargePercentage(&charge);
            LOG("[watch] %us: CPU %u MHz, GPU %u MHz, memory %u MHz; SoC %d C, board %d C; battery %u%%\n", tick * 2, hz[0] / 1000000,
                hz[1] / 1000000, hz[2] / 1000000, soc, pcb, charge);
        }
        watch_stage = 5;
        // (every 5 minutes at the detailed level, and whenever the game has made no list: only the threads that haven't ended)
        if ((tick % 150 == 0 && rt_log_level() >= LOG_DETAILED) || l == last_lists) {
            LOG("[watch] threads:\n");
            kernel::dump_threads();  // (takes the kernel lock: if this is the last line, a thread holds it)
        }
        // A game stuck with its thread busy (no list for 6 s): the profiler samples where the threads are, for 20 s, once a session.
        // game M1 stopped after its third level with the game's thread at 100% in a loop the thread dump only hints at
        // (2026-12-08): tools/switch/prof_symbols.py names the places from the build's .elf
        {
            static int still, sampling;
            static bool done;
            still = l == last_lists ? still + 1 : 0;
            if (still == 3 && !done && !profiling) {
                done = true, sampling = 10;
                LOG("[watch] no GPU list for 6 s: sampling where the game's threads are for 20 s\n");
                if (rt_log_level() == LOG_CRASHES) rt_log_crash("a freeze (no GPU list for 6 s)");
                prof::start();
                // (asked for with a file on the card, sdmc:/3ds-nx/freeze-dump.txt: the game's memory as it is now, beside its log, to
                // read on the PC what the loop is walking)
                struct stat fst;
                if (stat(CARD "/3ds-nx/freeze-dump.txt", &fst) == 0) {
                    kernel::dump_memory((kernel::save_root() + "/freeze").c_str());
                    LOG("[watch] the game's memory written to %s/freeze_<address>.bin\n", kernel::save_root().c_str());
                }
            } else if (sampling && --sampling == 0) {
                prof::stop();
                if (rt_log_level() == LOG_CRASHES) rt_log_crash("the freeze's samples");
            }
        }
        last_frame = f;
        last_lists = l;
        last_presented = p;
    }
}

// ---------------------------------------------------------------- the main loop: VBlank at the 3DS's 59.83 Hz
#ifdef RECOMP_UNIVERSAL
// "Close the game" in one started from nx2-flow: straight back to it, in this same process (leave_switch.cpp says what that takes).
// True: the loader can start the menu when this program ends. False: it can't, and the process ends, at HOME
namespace localplay { void stop(); }
void switch_sockets_close();  // share_switch.cpp
static bool back_to_menu() {
    const u64 began = armGetSystemTick();
    static std::atomic<bool> done{false};
    // (whatever this waits for may never come: then the process ends as it does without any of this)
    std::thread guard([] {
        leave::stay();
        for (int i = 0; i < 150; i++) {
            svcSleepThread(100000000ull);
            if (done) return;
        }
        LOG("[switch] going back to the menu took too long: to HOME instead\n");
        rt_log_sync();
        _exit(0);
    });
    std::string why;
    prof::stop();  // (it pauses the threads it samples)
    share::stop();
    localplay::stop();
    xfer::stop();  // (its poll of the network is a request to the system: end_threads can't end it there)
    gpu::texpack_stop();
    kernel::let_go_for_exit();
    bool ok = leave::end_threads(3000, why);
    if (ok) {
        gpu_close = true;
        for (int i = 0; i < 600 && !gpu_closed; i++) svcSleepThread(5000000ull);
        if (!gpu_closed) ok = false, why = "the renderer didn't close";
    }
    if (ok) {
        if (!gl_presents) framebufferClose(&present_fb);
        audoutExit();
        tsExit(), psmExit();
        switch_sockets_close();
        game_module::unload();
        gpu::shader_jit_close();
        svcSleepThread(20000000ull);  // (the GPU thread's last steps)
#ifdef __SWITCH2__
        // (the window's layer holds the root of the GPU's session, which gives it only once: released, the next program gets another)
        nwindowReleaseVi2Layer(nwindowGetDefault());
#endif
    }
    done = true;
    guard.join();
    if (ok) {  // can a program open the window and the GPU again here? The next one will
        Framebuffer fb;
        const Result rc = framebufferCreate(&fb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
        if (R_SUCCEEDED(rc)) framebufferClose(&fb);
        else ok = false, why = "the window can't be opened again";
#ifdef __SWITCH2__
        nwindowReleaseVi2Layer(nwindowGetDefault());
#endif
    }
    if (ok) ok = leave::clean(why);
    if (ok) LOG("[switch] back to the menu: ready in %.0f ms\n", armTicksToNs(armGetSystemTick() - began) / 1e6);
    else LOG("[switch] can't go straight back to the menu: %s\n", why.c_str());
    return ok;
}
#endif
// A frame that isn't done when the VBlank comes waits for the next, a whole one more: a game whose frames take 17 ms went at 40, not at 58, with
// every part of the console half idle (2026-12-27: its thread and the one that draws take turns, and neither is busy for long). So the VBlank
// waits for one that is almost there. The ones after it come when they were due: the time a frame took too long is taken from the next, and
// the game goes as fast as it should.
static void wait_for_frame(steady_clock::time_point due) {
    constexpr auto k_most = milliseconds(8);
    bool works = true;
    if (!kernel::gsp_frame_late(&works)) return;
    int idle = 0;  // (nobody at work for a while: nothing comes)
    while (steady_clock::now() - due < k_most && idle < 4) {
        svcSleepThread(250000);
        if (!kernel::gsp_frame_late(&works)) {
            frames_awaited++;
            return;
        }
        idle = works ? 0 : idle + 1;
    }
    frames_lost++;
}
static void start_marker_done();  // (below: the log at a start the last one didn't get through)
void frontend_run() {
    spawn(watchdog_thread, 256 << 10, 0);
    spawn(hang_thread, 64 << 10, 0);
    spawn(gpu_thread, 4 << 20, 2);
    spawn(hid_thread, 256 << 10, 0);
    spawn(stats_thread, 32 << 10, 0);
    spawn(audio_thread, 256 << 10, 0);
    // the GPU renderer owns the window and draws the screens on the GPU thread; the software one leaves it to present_thread
    gl_presents = gpu::metal_active();
    if (!gl_presents) spawn(present_thread, 256 << 10, 0);
    appletSetMediaPlaybackState(true);  // no screen dimming while playing
    beat::start();
    const auto frame = nanoseconds(16715000ll);
    auto next_vblank = steady_clock::now() + frame;
    auto next_time = steady_clock::now();
    u64 frames = 0;
    console_sleep::start();
#ifdef TORONJA_DESKTOP
    desktop::title(g_game.name), desktop::playing(true);
#else
    process_games::start();
#endif
    while (appletMainLoop() && !quit_requested) {
        console_sleep::tick(cfg.sleep_lid);
        std::this_thread::sleep_until(next_vblank);
        if (steady_clock::now() - next_vblank > frame * 8) next_vblank = steady_clock::now();
        wait_for_frame(next_vblank);
        trace::on = rt_log_level() >= LOG_DETAILED;
        trace::mark(trace::VBLANK, 0);
        kernel::gsp_vblank();
        g_frame = ++frames;
        if (trace::on) {  // the frames that took more than a VBlank, one by one
            static u64 last_picture;
            static int none;
            static u32 told;
            const u64 t = trace::now();
            const int pace = kernel::gsp_pace();
            if (pace == 1) {
                if (none && none < 30 && told < 600) trace::report(frames, last_picture, t, none + 1, told++ < 150);
                last_picture = t, none = 0;
            } else {
                none = pace ? none + 1 : 0;
            }
        }
        if (frames == 600) start_marker_done();  // (10 s of the game: a start that got through)
        if (!cfg.peek.empty()) {  // switch.txt's peek
            static u32 last[8], lines;
            for (size_t i = 0; i < cfg.peek.size() && lines < 500; i++)
                if (const u32 v = r32(cfg.peek[i]); v != last[i] || frames == 1) LOG("[peek] %08x = %08x\n", cfg.peek[i], v), last[i] = v, lines++;
        }
        if (steady_clock::now() >= next_time) {
            update_shared_page_time();
            next_time = steady_clock::now() + seconds(1);
        }
        {
            std::lock_guard<std::mutex> lk(present_m);
            present_due = true;
        }
        present_cv.notify_one();
        if (gl_presents) {
            vblank_ns = armTicksToNs(armGetSystemTick());
            gl_present_due = true;
            kernel::gx_break = true;
            kernel::frontend_wake();  // the GPU thread presents between command lists
        }
        next_vblank = beat::after(next_vblank);
    }
    // Closing: the HOME menu's "close", or + and - held (quit_requested). What the game wrote is on the card already (fs.cpp writes
    // through), and so is every log line (core.cpp syncs each); the threads' places go in the log last, for the next look at it.
    LOG("[switch] closing (%s) at VBlank %llu\n", quit_requested ? "+ and - held" : "from the HOME menu", (unsigned long long)g_frame);
    if (quit_requested) kernel::dump_threads();
    console_sleep::stop();
    audoutStopAudioOut();
    appletSetMediaPlaybackState(false);
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);  // (the loading bar's, if the game closed during it)
    clocks::release();  // (the system's clocks, before the HOME menu or the next program)
    measured_save();
#ifdef RECOMP_UNIVERSAL
    usb::give_up();  // (a read that waits for its drive)
#endif
    hid_stop = true;  // (before _exit closes hid: see hid_stop)
    gpu_park = true;  // (and vi and nvservices: see gpu_park)
    kernel::frontend_wake();
    for (int i = 0; i < 400 && !(hid_stopped && (gpu_parked || !gl_presents)); i++) svcSleepThread(5000000ull);
    if (gl_presents && !gpu_parked) LOG("[switch] the GPU thread didn't stop in 2 s: closing anyway\n");
    const bool stopped = kernel::stop_for_exit(1000);
    if (!stopped) LOG("[switch] a thread of the game was still in a host call after 1 s: closing anyway\n");
    if (gl_presents) gpu::card_threads_close();
#ifdef RECOMP_UNIVERSAL
    if (stopped) usb::close();
    // nx2-flow's mark (its docs/plugins.md, "Going back to the menu"): this ends at HOME, and the next homebrew menu opened is it, once
    if (!g_return.empty() && !access(CARD "/nx2-flow/hbmenu.nro", F_OK))
        if (FILE *f = fopen(CARD "/nx2-flow/return.txt", "w")) fprintf(f, "%s\n%lld\n", g_return.c_str(), (long long)time(nullptr)), fclose(f);
    // (closed from HOME, it ends there)
    // "Close game": straight back to the program that started this, in this process (back_to_menu gives everything back, and says no if
    // the window can't be opened again: then HOME, as above). sdmc:/3ds-nx/direct-return.txt with 0 or 1 turns it off or on. On a
    // Switch 1 it has never been run: off
#ifdef __SWITCH2__
    int direct_return = 1;
#else
    int direct_return = 0;
#endif
    if (FILE *f = fopen(CARD "/3ds-nx/direct-return.txt", "r")) {
        if (fscanf(f, "%d", &direct_return) != 1) direct_return = 1;
        fclose(f);
    }
    const std::string &next = g_return.empty() ? g_self : g_return;
    // The sixth game of this process ends at HOME, as one more could end in the system's own error. Its threads are ended and the GPU given
    // back first all the same: with the game's threads left running, one of two such ends was a data abort (2168-0002) on 2026-12-19.
    const bool full = process_games::full();
    if (direct_return && quit_requested && !next.empty() && envHasNextLoad() && stopped && hid_stopped && (gpu_parked || !gl_presents) && back_to_menu()) {
        if (!full) {  // (nx2-flow's mark stays for the next opening from HOME)
            remove(CARD "/nx2-flow/return.txt");
            __nx_applet_exit_mode = 0;
            envSetNextLoad(next.c_str(), ("\"" + next + "\"").c_str());
        }
        process_games::say("closed");
        if (full) LOG("[switch] closed: %d games in this process, so it ends at HOME\n", process_games::opened());
        else LOG("[switch] closed: %s is next\n", next.c_str());
        rt_log_sync();
        fflush(nullptr);
        for (int fd = 3; fd < 1024; fd++) close(fd);  // (files the game left open would stay open for the next program)
        _exit(0);
    }
#endif
    LOG("[switch] closed\n");
    rt_log_sync();
    fflush(nullptr);
#ifdef TORONJA_DESKTOP
    desktop::again(quit_requested);  // ("Close game": the list again; the window closed: no more)
#endif
    // The whole process, not just this program: the Homebrew loader would take back a process where the game's threads still run. With
    // __nx_applet_exit_mode 1 (below) libnx ends it through the applet manager's own exit, as a game does: svcExitProcess alone left the
    // console reporting an error (2026-11-21). _exit, not exit: no static destructors while the game's threads still use them.
    _exit(0);
}

// A start that ends before the game's first 10 s leaves no log: the lines reach the card every 100 ms (core.cpp's log_writer), and a
// crash takes the last of them with it (the deko3d renderer's first start on the Switch 2: log.txt empty, 2026-12-15). starting.txt in
// the save folder is there from the log's opening to 10 s of the game; found at a start, the last start didn't get through, and this
// one writes every line to the card as it's logged, slower, until its own 10 s.
extern bool g_log_each_line;
static std::string start_marker_path() { return kernel::save_root() + "/starting.txt"; }
static void start_marker_open() {
    const std::string p = start_marker_path();
    if (FILE *f = fopen(p.c_str(), "rb")) {
        fclose(f);
        g_log_each_line = true;
        LOG("[switch] the last start didn't reach 10 s of the game (%s is there): every line goes to the card at once until 10 s\n", p.c_str());
    } else if (FILE *m = fopen(p.c_str(), "wb")) {
        fclose(m);
    }
}
static void start_marker_done() {
    remove(start_marker_path().c_str());
    if (g_log_each_line) LOG("[switch] 10 s of the game: the log goes to the card every 100 ms again\n");
    g_log_each_line = false;
}

// sdmc:/3ds-nx/boot.txt: how far start-up got, opened and closed at each step so it reaches the card whatever happens next (it is there
// before log.txt is, and names the build, so it also shows which NRO ran)
static void boot_stage(const char *what, bool first = false) {
    mkdir(CARD "/3ds-nx", 0777);
    if (FILE *f = fopen(CARD "/3ds-nx/boot.txt", first ? "w" : "a")) {
        fprintf(f, "%s\n", what);
        fclose(f);
    }
}

static bool is_dir(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// The Miis made in the console's Mii editor, for the games that ask for Miis: Mii Maker's database, the player's Mii, the Mii Selector
// (services/misc.cpp, fs.cpp, apt.cpp take them from kernel::g_host_miis; without one, the racing game says "You have no Mii").
// The console keeps them in its own format with more colours and glasses than a 3DS has; each is written here as 3DS store data
// (3dbrew's "Mii format"), the colours and glasses through the tables the console's own software uses when it writes a Mii to an
// amiibo (as open-source Switch emulators list them, core/hle/service/mii/types/raw_data.cpp). The first Mii is the player's.
// A Mii keeps the same id from one start to the next (made from the console's id for it), so a game finds again the one it saved.
static const u8 k_mii_skin[10] = {0, 1, 2, 3, 4, 5, 0, 1, 5, 5};
static const u8 k_mii_hair[100] = {
    0, 1, 2, 3, 4, 5, 6, 7, 0, 4, 3, 5, 4, 4, 6, 2, 0, 6, 4, 3, 2, 2, 7, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 4, 4, 4, 4, 4, 4, 4, 0, 0, 4, 4, 4, 4, 4, 4, 0, 0, 0, 4, 4, 4, 4, 4, 4, 5, 5, 5,
    4, 4, 4, 4, 4, 4, 4, 5, 7, 5, 7, 7, 7, 7, 7, 6, 7, 7, 7, 7, 7, 3, 7, 7, 7, 7, 7, 0, 4, 4, 4, 4};
static const u8 k_mii_eye[100] = {
    0, 2, 2, 2, 1, 3, 2, 3, 0, 1, 2, 3, 4, 5, 2, 2, 4, 2, 1, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 0, 0, 4, 4, 4, 4, 4, 4, 4, 1, 0, 4, 4, 4, 4, 4, 4, 4, 0, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 3, 3, 3, 3, 2, 2, 2, 2, 2, 1, 1, 1, 1, 1, 1};
static const u8 k_mii_mouth[100] = {
    4, 4, 4, 4, 4, 4, 4, 3, 4, 4, 4, 4, 4, 4, 4, 1, 4, 4, 4, 0, 1, 2, 3, 4, 4, 2, 3, 3, 4, 4, 4, 4, 1, 4,
    4, 2, 3, 3, 4, 4, 4, 4, 4, 4, 4, 3, 3, 3, 4, 4, 4, 3, 3, 3, 3, 3, 4, 4, 4, 4, 4, 3, 3, 3, 3, 4, 4, 4,
    4, 3, 3, 3, 3, 3, 3, 4, 4, 3, 3, 3, 3, 3, 3, 4, 3, 3, 3, 3, 3, 4, 0, 3, 3, 3, 3, 4, 3, 3, 3, 3};
static const u8 k_mii_glass_color[100] = {
    0, 1, 1, 1, 5, 1, 1, 4, 0, 5, 1, 1, 3, 5, 1, 2, 3, 4, 5, 4, 2, 2, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 5, 5, 5, 5, 5, 5, 0, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 1, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 5, 5, 5, 5};
static const u8 k_mii_glass_type[20] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 1, 3, 7, 7, 6, 7, 8, 7, 7};

static std::array<u8, 0x60> mii_as_3ds(const MiiCharInfo &c, int stock) {
    std::array<u8, 0x60> m{};
    const auto at = [](const u8 *t, size_t n, u8 i) -> u32 { return t[i < n ? i : 0]; };
    const auto put16 = [&](size_t o, u32 v) { m[o] = (u8)v, m[o + 1] = (u8)(v >> 8); };
    const auto put32 = [&](size_t o, u32 v) { put16(o, v), put16(o + 2, v >> 16); };
    u32 h = 2166136261u;  // (FNV-1a of the console's id for this Mii)
    for (u8 b : c.create_id.uuid.uuid) h = (h ^ b) * 16777619u;
    if (stock >= 0) h = 0x0570C000u + (u32)stock;  // (a stock Mii is given a new id each time it is read: its number instead)
    m[0x00] = 3;
    m[0x01] = (u8)(1 | (c.unk_x26 & 3) << 4);  // may be copied; the name's character set
    m[0x03] = 0x30;                            // made on a 3DS, as far as a game can tell (see mii_3ds)
    memcpy(&m[0x04], "3dsnxMii", 8);           // the console that made it: one made-up id for all of them
    const u32 id = 0x90000000u | (h & 0x0FFFFFFFu);  // an ordinary Mii (not a special one), then what tells it from the others
    m[0x0C] = (u8)(id >> 24), m[0x0D] = (u8)(id >> 16), m[0x0E] = (u8)(id >> 8), m[0x0F] = (u8)id;
    static const u8 mac[6] = {0x40, 0xF4, 0x07, 0x3D, 0x5E, 0x01};
    memcpy(&m[0x10], mac, 6);
    put16(0x18, (c.mii_sex & 1) | (u32)(c.mii_color & 15) << 10);  // no birthday; not a favourite
    for (int i = 0; i < 10 && c.mii_name[i]; i++) put16(0x1A + 2 * i, c.mii_name[i]), put16(0x48 + 2 * i, c.mii_name[i]);  // (its own maker)
    m[0x2E] = c.mii_height & 0x7F, m[0x2F] = c.mii_width & 0x7F;
    m[0x30] = (u8)((c.mii_face_shape & 15) << 1 | at(k_mii_skin, 10, c.mii_face_color) << 5);
    m[0x31] = (u8)((c.mii_wrinkles_style & 15) | (c.mii_makeup_style & 15) << 4);
    m[0x32] = c.mii_hair_style;
    m[0x33] = (u8)(at(k_mii_hair, 100, c.mii_hair_color) | (c.mii_has_hair_flipped & 1) << 3);
    put32(0x34, (c.mii_eye_style & 63) | at(k_mii_eye, 100, c.mii_eye_color) << 6 | (u32)(c.mii_eye_size & 15) << 9 |
                    (u32)(c.mii_eye_thickness & 7) << 13 | (u32)(c.mii_eye_angle & 31) << 16 | (u32)(c.mii_eye_pos_x & 15) << 21 |
                    (u32)(c.mii_eye_pos_y & 31) << 25);
    put32(0x38, (c.mii_eyebrow_style & 31) | at(k_mii_hair, 100, c.mii_eyebrow_color) << 5 | (u32)(c.mii_eyebrow_size & 15) << 8 |
                    (u32)(c.mii_eyebrow_thickness & 7) << 12 | (u32)(c.mii_eyebrow_angle & 15) << 16 | (u32)(c.mii_eyebrow_pos_x & 15) << 21 |
                    (u32)(c.mii_eyebrow_pos_y & 31) << 25);
    put16(0x3C, (c.mii_nose_style & 31) | (u32)(c.mii_nose_size & 15) << 5 | (u32)(c.mii_nose_pos & 31) << 9);
    put16(0x3E, (c.mii_mouth_style & 63) | at(k_mii_mouth, 100, c.mii_mouth_color) << 6 | (u32)(c.mii_mouth_size & 15) << 9 |
                    (u32)(c.mii_mouth_thickness & 7) << 13);
    put16(0x40, (c.mii_mouth_pos & 31) | (u32)(c.mii_mustache_style & 7) << 5);
    put16(0x42, (c.mii_beard_style & 7) | at(k_mii_hair, 100, c.mii_facial_hair_color) << 3 | (u32)(c.mii_mustache_size & 15) << 6 |
                    (u32)(c.mii_mustache_pos & 31) << 10);
    put16(0x44, at(k_mii_glass_type, 20, c.mii_glasses_style) | at(k_mii_glass_color, 100, c.mii_glasses_color) << 4 |
                    (u32)(c.mii_glasses_size & 15) << 7 | (u32)(c.mii_glasses_pos & 31) << 11);
    put16(0x46, (c.mii_has_mole & 1) | (u32)(c.mii_mole_size & 15) << 1 | (u32)(c.mii_mole_pos_x & 31) << 5 | (u32)(c.mii_mole_pos_y & 31) << 10);
    const u16 crc = kernel::mii_crc16(m.data(), 0x5E);
    m[0x5E] = (u8)(crc >> 8), m[0x5F] = (u8)crc;
    return m;
}

// (before the services start) kernel::g_host_miis from the console's Mii editor. Nothing read (no Mii made, or the service not to be
// had): the games get what they got before, a stand-in Mii and an empty Mii Maker.
static void read_console_miis() {
    Result rc = miiInitialize(MiiServiceType_User);
    if (R_FAILED(rc)) {
        LOG("[switch] the console's Miis: the Mii service gave %08x; games get the stand-in Mii\n", rc);
        return;
    }
    MiiDatabase db;
    bool stock = false;
    if (R_SUCCEEDED(rc = miiOpenDatabase(&db, MiiSpecialKeyCode_Normal))) {
        static MiiCharInfo infos[100];
        s32 total = 0;
        rc = miiDatabaseGet1(&db, MiiSourceFlag_Database, infos, 100, &total);
        // none made on this console: its stock Miis (the six every console has) rather than no Mii at all
        if (R_SUCCEEDED(rc) && total <= 0) stock = true, rc = miiDatabaseGet1(&db, MiiSourceFlag_Default, infos, 100, &total);
        if (R_SUCCEEDED(rc)) {
            for (s32 i = 0; i < total && i < 100; i++) kernel::g_host_miis.push_back(mii_as_3ds(infos[i], stock ? i : -1));
            if (total > 0) kernel::g_host_my_mii = 0;
        }
        miiDatabaseClose(&db);
    }
    miiExit();
    if (R_FAILED(rc)) LOG("[switch] the console's Miis: reading them gave %08x; games get the stand-in Mii\n", rc);
    else LOG("[switch] the console's Miis: %u, %s; the first is the player's\n", (unsigned)kernel::g_host_miis.size(),
             stock ? "its stock ones (none made in its Mii editor)" : "made in its Mii editor");
}

// what the screen before the game shows when the game's own file doesn't say (launch_switch.h): the builder's choice for this game
#ifndef RECOMP_START_VIEW
#define RECOMP_START_VIEW 0
#endif
int launch::default_start_view = RECOMP_START_VIEW;
#ifndef RECOMP_FPS60
#define RECOMP_FPS60 0
#endif
int launch::default_fps60 = RECOMP_FPS60;
#ifndef RECOMP_FSR
#define RECOMP_FSR 0
#endif
int launch::default_fsr = RECOMP_FSR;
// how long the game's loads take when its own file doesn't say: the builder's choice (build_switch.py --fast-loads; fs.cpp)
#ifndef RECOMP_FAST_LOADS
#define RECOMP_FAST_LOADS 0
#endif
int launch::default_fast_loads = RECOMP_FAST_LOADS;

#ifdef RECOMP_UNIVERSAL
extern "C" int ds_play(const char *path);   // port/ds/switch/main.cpp, the whole of port/ds behind it (build_switch.py, ds_part)
#ifndef TORONJA_DESKTOP
extern "C" int gba_play(const char *path);  // port/gba/switch/main.cpp, the same (gba_part)
#endif

// Another console's game, played to its end; then the list (or the program that started this one) again. Nothing of the 3DS's runtime has
// started: port/ds and port/gba have their own processors, picture and sound, and share only the console with it.
static bool plays_apart(const std::string &file) { return direct::is_nds(file) || (!k_desktop && (direct::is_gb(file) || file == direct::k_no_cartridge)); }
[[noreturn]] static void play_apart(const std::string &path) {
    boot_stage(("another console's game: " + path).c_str());
#ifdef TORONJA_DESKTOP
    const int full = ds_play(path.c_str());
#else
    const int full = direct::is_nds(path) ? ds_play(path.c_str()) : gba_play(path.c_str());
#endif
#ifdef TORONJA_DESKTOP
    desktop::again(!desktop::closing());  // (the list again)
#endif
    usb::close();
#ifdef __SWITCH2__
    nwindowReleaseVi2Layer(nwindowGetDefault());  // (as back_to_menu: the window's layer holds the root of the GPU's session)
#endif
    const std::string &next = g_return.empty() ? g_self : g_return;
    // Every thread ended and the heap as it was given: the next program in this process takes what it finds there for zeros
    std::string why;
    const bool clean = leave::end_threads(3000, why) && leave::clean(why);
    boot_stage(clean ? "the game closed" : ("the game closed, and can't go straight back: " + why).c_str());
#ifndef __SWITCH2__
    const bool home = home_menu::from_icon();
#else
    const bool home = false;
#endif
    __nx_applet_exit_mode = full || home || !clean;
    if (envHasNextLoad()) envSetNextLoad(full ? "" : next.c_str(), full || next.empty() ? "" : ("\"" + next + "\"").c_str());
    if (clean && !full) remove(CARD "/nx2-flow/return.txt");  // (nx2-flow's mark stays for the next opening from HOME)
    fflush(nullptr);
    _exit(0);
}
#endif

int main(int argc, char **argv) {
#ifdef RECOMP_EMULATOR
    // (yuzu may refuse the GPU's service when it is opened again after the list of games, and libnx then waits for its memory for good: one
    // reference is kept from the start)
    nvInitialize();
#endif
    g_argv = argv;
#ifdef RECOMP_UNIVERSAL
    boot_stage("Toronja Loader, built " __DATE__ " " __TIME__, true);
#else
    boot_stage("3ds-nx " RECOMP_GAME_NAME ", built " __DATE__ " " __TIME__, true);
#endif
    // any of eight controllers (padInitializeAny reads them all as one): with one player only, a second controller beside the
    // console's own Joy-Con is put aside by the system, its HOME too
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    // The 512 MB of guest memory and the game's threads need an application's memory: the album applet has about 440 MB
    const AppletType at = appletGetAppletType();
    boot_stage(("applet type " + std::to_string((int)at)).c_str());
    if (at != AppletType_Application && at != AppletType_SystemApplication)
        early_error("This needs the console's full memory. Start it from a game's icon\n  while holding R (title takeover), not from the album.");

#ifdef RECOMP_UNIVERSAL
    // the game to start: the one asked for (--game <title id, or a file's path>: the HOME menu's icons and nx2-flow), or one
    // chosen from the card's. --return <NRO>: what to go to on leaving its menus (nx2-flow);
    // --update and --dlc on|off: kept as the game's choice; --options: its options first
    {
        std::string want, why, back;
        games_menu::Asked asked;
        for (int i = 1; i < argc; i++) {
            std::string k = argv[i], v;
#ifdef TORONJA_DESKTOP
            if (k.rfind("--", 0)) want = k, std::replace(want.begin(), want.end(), '\\', '/');  // (a file dropped on the program)
#endif
            if (k.rfind("--", 0)) continue;
            if (const size_t eq = k.find('='); eq != k.npos) v = k.substr(eq + 1), k.resize(eq);
            else if (i + 1 < argc && strncmp(argv[i + 1], "--", 2) && k != "--options") v = argv[++i];
            const int on = v == "on" || v == "1" ? 1 : v == "off" || v == "0" ? 0 : -1;
            // (--set key=value: launch_switch.cpp's asked_options)
            if (k == "--game") want = v;
            else if (k == "--return") back = v;
            else if (k == "--update") asked.update = on;
            else if (k == "--dlc") asked.dlc = on;
            else if (k == "--wide") asked.wide = on;
            else if (k == "--options") asked.options = true;
        }
        if (!back.empty() && back[0] == '/') back = CARD + back;  // (the loader opens it as it is, and ends in an error without)
        if (!back.empty() && access(back.c_str(), F_OK)) back.clear();
        g_return = back;
        // (chosen in this NRO's own list, with no menu to go back to: the list again)
        if (back.empty() && want.empty() && argc > 0 && argv[0]) {
            std::string self = argv[0];
            if (self[0] == '/') self = CARD + self;
            if (self.size() > 4 && !strcasecmp(self.c_str() + self.size() - 4, ".nro") && !access(self.c_str(), F_OK)) g_self = self;
        }
        if (!back.empty() && envHasNextLoad()) envSetNextLoad(back.c_str(), ("\"" + back + "\"").c_str());
        if (!want.empty() && want[0] == '/') want = CARD + want;
        mkdir(CARD "/3ds-nx", 0777);
#ifdef TORONJA_DESKTOP
        if (const std::string no = desktop::bad_place(); !no.empty()) early_error(no.c_str());
#endif
        // (before any game, however it is started: the stand-ins for the 3DS's own files the card may lack)
        if (const int n = direct::put_open_system_files(CARD)) boot_stage(("open system files written: " + std::to_string(n)).c_str());
        usb::add_device();
        atexit([] { usb::close(); });  // (leaving the menus: the next program may want the drive)
        boot_stage(want.empty() ? "the list of games" : ("opening " + want).c_str());
        direct::Title t;
        if (plays_apart(want)) {
            if (usb::on_drive(want) && !games_menu::usb_ready(why)) early_error(("The USB drive can't be read: " + why + ".").c_str(), !back.empty());
            play_apart(want);
        }
        if (want.empty()) {
            if (const std::string file = games_menu::choose(t); !file.empty()) play_apart(file);
        } else if (!games_menu::open(want, asked, t, why)) boot_stage(why.c_str()), early_error((want + "\n  can't be played: " + why + ".").c_str(), !back.empty());
        use_title(t);
        boot_stage((std::string("game: ") + game_name()).c_str());
    }
#endif
    std::string dir = std::string(CARD "/3ds-nx/games/") + game_name();
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "-v") g_verbose = 1;
        else if (a == "-vv") g_verbose = 2;
        else if (a == "--launched") continue;  // (launch_switch.cpp: the other renderer's screen chose this one)
#ifndef RECOMP_UNIVERSAL  // (with no game inside, its folder is its title's, and the rest was read above)
        else dir = a;
#endif
    }
    if (!is_dir(dir)) early_error(("The game's files aren't on the SD card. Put them in\n  " + dir + "\n  (exheader.bin, code.bin, romfs.bin, exefs/).").c_str());

    // The rasterizer's worker pool: one worker beside the GPU thread (gpu.cpp counts the GPU thread as the first of GPU_THREADS)
    read_config();
    // The game's own render settings (tools/switch/build_switch.py copies games/<game>/render.txt there): "precise_position = 0" turns
    // off "precise" on vertex positions (dk_vertex_text.h's dk_precise), for a game whose far-plane clear it clips away. The in-game
    // menu's Advanced can choose otherwise (its "Exact vertex depth", kept per game, from the next start).
    int precise_position = 1;  // 0 off, 1 on, 2 exact another way (dk_vertex_text.h's dk_precise)
    bool precise_from_screen = false;
    if (FILE *f = fopen((dir + "/render.txt").c_str(), "r")) {
        char line[128];
        int v;
        while (fgets(line, sizeof line, f)) {
            if (sscanf(line, " precise_position = %d", &v) == 1) precise_position = v < 0 ? 0 : v > 2 ? 1 : v;
            // 0: the 3DS's second core's threads don't run beside the first's (kernel.cpp's beside); the menus can choose otherwise
            if (sscanf(line, " second_core = %d", &v) == 1) second_core_game = v != 0;
            // the clocks this game recommends (the overclocking view's *), MHz, 0 the system's
            static const char *const k_rec[clocks::COUNT] = {" clock_cpu = %d", " clock_gpu_handheld = %d", " clock_gpu_docked = %d",
                                                             " clock_mem = %d"};
            for (int d = 0; d < clocks::COUNT; d++)
                if (sscanf(line, k_rec[d], &v) == 1) rec_game[d] = std::max(v, 0);
        }
        fclose(f);
    }
    // the console's language, for a game that has it (services/cfg.cpp: the game's settings.ini, set from the menu, comes first)
    if (R_SUCCEEDED(setInitialize())) {
        u64 code = 0;
        SetLanguage lang;
        if (R_SUCCEEDED(setGetSystemLanguage(&code)) && R_SUCCEEDED(setMakeLanguage(code, &lang))) {
            static const s8 k_3ds[SetLanguage_Total] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 1, 2, 5, 6, 11, 9};
            kernel::g_system_language = lang < SetLanguage_Total ? k_3ds[lang] : -1;
        }
        setExit();
    }
    std::string layout_problems;
    std::string mod_dir;  // sdmc:/3ds-nx/mods/<title id>, by the game's own header: it isn't loaded yet
    if (FILE *h = cfg.mods ? fopen((dir + "/exheader.bin").c_str(), "rb") : nullptr) {
        u8 id[8];
        char tid[17];
        if (!fseek(h, 0x200, SEEK_SET) && fread(id, 1, 8, h) == 8) {
            for (int i = 0; i < 8; i++) snprintf(tid + i * 2, 3, "%02X", id[7 - i]);
            mod_dir = std::string(CARD "/3ds-nx/mods/") + tid;
        }
        fclose(h);
    }
    const int own_layouts = layouts::load(dir, mod_dir, &layout_problems);  // (before the options: they count the layouts)
    r3_layouts = layouts::all_bits();
    launch::Options o = launch::defaults();  // (switch.txt's, for what the game's own file doesn't have yet)
    {  // the screen before the game: settings, and which renderer's NRO starts it (launch_switch.cpp)
        o.languages = kernel::regions_languages(smdh_regions(dir + EXEFS_PREFIX "icon.bin"));
        o.console_language = kernel::g_system_language;
        o.slots_used = slots_used(dir);
        // (the frame rate is shown only in a game where the player turned it on: switch.txt's show_fps, which older menus wrote for
        // every game, no longer starts a game with it on)
        o.res_handheld = cfg.res_handheld, o.res_docked = cfg.res_docked, o.layout = cfg.layout, o.soft = !cfg.gl;
        o.precise = precise_position, o.gpu_effects = cfg.gpu_effects, o.gpu_vs = cfg.gpu_vs, o.shader_bar = cfg.shader_bar;
        o.second_core_game = second_core_game;
        o.dyn_res = cfg.dyn_res;
        o.output = cfg.output, o.aspect = cfg.aspect, o.aspect_bottom = cfg.aspect_bottom;
        const launch::Result r = launch::run(game_name(), dir.c_str(), o, argc, argv);
        boot_stage(r == launch::Result::Start ? "launch screen: start" : r == launch::Result::Leave ? "launch screen: the other renderer" : "launch screen: left");
        if (r == launch::Result::Quit) {
#ifdef TORONJA_DESKTOP
            desktop::again(!desktop::closing());  // (the list again)
#endif
            __nx_applet_exit_mode = 0;  // (back to the Homebrew menu)
#if defined(RECOMP_UNIVERSAL) && !defined(__SWITCH2__)
            if (home_menu::from_icon()) __nx_applet_exit_mode = 1;  // (back to HOME)
#endif
            exit(0);
        }
#ifdef RECOMP_UNIVERSAL
        usb::in_game(true);  // (a drive taken out from here on is waited for)
#endif
        cfg.res_handheld = o.res_handheld, cfg.res_docked = o.res_docked, cfg.layout = o.layout, cfg.show_fps = o.show_fps, cfg.gl = !o.soft;
        cfg.gpu_effects = o.gpu_effects, cfg.shader_bar = o.shader_bar;
        cfg.show_res = o.show_res, cfg.show_stats = o.show_stats;
        cfg.log_level = o.log_level;
        rt_log_set_level(cfg.log_level);  // (the lines before this were the normal level's)
        cfg.local_play = local_play_started = o.local_play;
        cfg.one_eye = o.one_eye, kernel::gsp_set_one_eye(cfg.one_eye);
        cfg.second_core = o.second_core, kernel::set_second_core(second_core_on());
        LOG("[switch] second core beside the first: %s, %s\n", second_core_on() ? "on" : "off", cfg.second_core < 0 ? "the game's own" : "chosen in the menu");
        cfg.fast_loads = o.fast_loads, kernel::fs_set_fast_loads(cfg.fast_loads);
        cfg.l3_action = o.l3_action, cfg.r3_action = o.r3_action, cfg.pointer_stick = o.pointer_stick;
        cfg.buttons = o.buttons, cfg.combos = o.combos, cfg.overlay = o.overlay, cfg.sleep_lid = o.sleep_lid, layouts::set_overlay(cfg.overlay);
        cfg.start_view = o.start_view;
        cfg.fps60 = o.fps60;
        cfg.fsr = o.fsr, cfg.filter = o.filter;
        cfg.dyn_res = o.dyn_res;
        cfg.output = o.output, cfg.aspect = o.aspect, cfg.aspect_bottom = o.aspect_bottom, use_aspect();
        cfg.cheats = o.cheats;
        cfg.new_3ds = new_3ds_started = o.new_3ds != 0;
        kernel::set_new_3ds(cfg.new_3ds);  // (before the game asks)
        localplay::set_mode(k_desktop ? 0 : cfg.local_play);  // (before the services start: nwm::UDS is the one with a link, or the one without)
        read_console_miis();
        if (o.gpu_vs != (cfg.gpu_vs != 0)) cfg.gpu_vs = o.gpu_vs;  // (switch.txt's 2, checked once, stays while the game says GPU)
        r3_layouts = o.r3_layouts;  // (the layout it starts in may be one R3 skips: R3 then goes to the next it has)
        precise_choice = o.precise_choice, precise_game = precise_position;
        precise_from_screen = o.precise != precise_position;
        precise_position = precise_now = o.precise;
        kernel::g_save_slot = o.save_slot;  // (the runtime's save folders: services/fs.cpp's save_data_root)
        if (r == launch::Result::Leave) exit(0);
    }
    setenv("GPU_THREADS", std::to_string(cfg.gpu_threads).c_str(), 0);
    // texture packs (Citra/Azahar/Toronja layout, also under load/) and RomFS mods: the runtime looks for the game's folder once
    if (cfg.textures && cfg.gl) {
        setenv("RECOMP_TEXTURE_DIRS", CARD "/3ds-nx/textures;sdmc:/3ds-nx/load/textures", 0);
        setenv("RECOMP_TEXTURE_MB", std::to_string(cfg.texture_mb).c_str(), 0);
    }
    if (cfg.mods) setenv("RECOMP_MODS_DIR", CARD "/3ds-nx/mods", 0);
    // vertex programs on the CPU: vertex.cpp would try Metal's compute kernels (metal_vs_kernel) with a GPU backend active
    setenv("GPU_CPU_VS", "1", 0);
    pin_to(0);
    boot_stage("guest memory");
    mem::init();
    boot_stage("loading the game");
    load_game(dir);
    boot_stage(("save folder " + kernel::save_root()).c_str());
    std::filesystem::create_directories(kernel::save_root());
    rt_log_open(kernel::save_root() + "/log.txt");
    boot_stage("log open: the rest is in log.txt");
    start_marker_open();
#ifdef RECOMP_UNIVERSAL
    {
        std::string why;
        boot_stage("loading the game's code");
        if (!game_module::load(dir, why)) {
            boot_stage(why.c_str());
            early_error(("The game's code couldn't be loaded:\n  " + why).c_str());
        }
    }
#endif
    if (cfg.transfer) xfer::start();
    if (cfg.profile == 2) prof::in_frames();
    if (cfg.profile) profiling = true, prof::start();
    g_fatal_hook = show_fatal;
    gpu::gl_set_scale(cfg.res_handheld, cfg.res_docked);
    gpu::gl_set_dynamic_res(cfg.dyn_res);
    gpu::gl_set_output(cfg.output);
    measured_load();
    gpu::gl_set_effects(cfg.gpu_effects);
    gpu::gl_set_shader_wait(cfg.shader_wait, cfg.shader_wait_ms);
    gpu::gl_fps60_set(cfg.gl ? cfg.fps60 : 0);  // (the GPU renderers only)
    gpu::gl_set_fsr(cfg.fsr);
    set_filter();
    cheats::set_enabled(cfg.cheats);
    {  // the game's cheats: one file by its title id, as Citra's and Luma's
        char tid[17];
        snprintf(tid, sizeof tid, "%016llX", (unsigned long long)g_game.program_id);
        const std::string base = std::string(CARD "/3ds-nx/cheats/") + tid;
        mkdir(CARD "/3ds-nx/cheats", 0777);
        cheats::open({base + ".txt", base + "/cheats.txt"}, std::string(CARD "/3ds-nx/launch/") + game_name() + ".cheats.txt");
    }
    if (cfg.fps60) LOG("[switch] frames in between: %s (mode %d)\n", launch::fps60_name(cfg.fps60), cfg.fps60);
    if (cfg.fsr) LOG("[switch] FSR 1: on, mode %d\n", cfg.fsr);
    cfg.layout = std::clamp(cfg.layout, 0, layouts::count() - 1);
    layout_index = cfg.layout;
    g_game_folder = dir, show_picture();
    wide_follow_layout();  // (before the game runs anything: some read the proportions once)
    std::set_terminate(on_terminate);
    atexit(on_exit);
    LOG("[switch] 3ds-nx: %s, from %s, applet type %d\n", g_game.name.c_str(), dir.c_str(), (int)at);
    if (own_layouts || layouts::game_wide() || !layout_problems.empty())
        LOG("[switch] layouts: %d of the game's own or a mod's (layouts.txt) after the %d built in%s%s%s\n", own_layouts, layouts::BUILT_IN,
            layouts::game_wide() ? "; the top screen at 16:9" : "",
            layout_problems.empty() ? "" : "; ", layout_problems.c_str());
    {
        std::string cores;
        for (int c : cfg.worker_cores) cores += (cores.empty() ? "" : ",") + std::to_string(c);
        LOG("[switch] config: renderer %s, gpu_vs %d, gpu_threads %d, worker_cores %s (sdmc:/3ds-nx/switch.txt)\n", cfg.gl ? "gl" : "soft",
            cfg.gpu_vs, cfg.gpu_threads, cores.c_str());
    }
    gpu::gl_precise_position(precise_position);
    LOG("[switch] shader bar: %s; R3 layouts %x; shader_wait %d (%d ms)\n", cfg.shader_bar ? "on" : "off", r3_layouts, cfg.shader_wait, cfg.shader_wait_ms);
    // (said at every start: turned off once in a menu, it stayed off for a day in every game, and the battles of one ran at 23 fps
    // with nothing in the log to say why, 2026-12-08)
    LOG("[switch] frame copies into textures on the GPU: %s; resolution %dx handheld, %dx docked\n",
        cfg.gpu_effects ? "on" : "OFF (Advanced in the menu: through memory, slower)", cfg.res_handheld, cfg.res_docked);
    LOG("[switch] exact vertex depth (precise position): %s, %s\n", precise_position == 2 ? "on, another way" : precise_position ? "on" : "off",
        precise_from_screen ? "chosen in the menu (Advanced)" : "the game's own (render.txt)");
    LOG("[switch] save slot %d: %s\n", kernel::g_save_slot, kernel::save_data_root().c_str());
    LOG("[switch] start: settings\n");
    settings_load();
    // the language the screen before the game chose: the game is told it from its start (services/cfg.cpp reads settings.ini's). A
    // game file without one (written before the screen had it) takes settings.ini's, the in-game menu's choice until then
    if (o.language_known && g_settings.language != o.language) {
        g_settings.language = o.language;
        settings_save();
    } else if (!o.language_known) {
        save_game_options();
    }
    LOG("[switch] start: services\n");
    kernel::init_services();
    LOG("[switch] start: GPU and audio\n");
    try {
        frontend_init();
    } catch (const std::exception &x) {
        LOG("[switch] frontend_init threw %s: %s\n", typeid(x).name(), x.what());
        throw;
    }
    LOG("[switch] start: the game's first thread at %08x, stack %x, priority %d\n", g_game.text_addr, g_game.stack_size, g_game.priority);
    kernel::BootInfo bi{g_game.text_addr, g_game.stack_size, g_game.priority, g_game.program_id};
    kernel::start(bi);
    LOG("[switch] start: VBlank loop\n");
    frontend_run();
    return 0;
}
