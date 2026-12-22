// What a DS game shows over its picture, as the 3DS games do: the frames a second, the 3D's resolution, the CPU's cores, the GPU's
// and the memory's load (each with its clock), and the options menu (+ and - together). The options are kept per game, in
// sdmc:/3ds-nx/games/<name>/options.txt.
#pragma once
#include <switch.h>

#include <string>
#include <vector>

namespace dsov {

struct Options {
    bool show_fps = false;
    bool show_res = false;
    bool show_stats = false;
    int res_handheld = 3, res_docked = 4;  // the 3D picture: times the DS's 256x192 (1 to 6)
    bool detailed_log = false;              // the log's lines every second, rather than every five
    int layout = 0;
    int geometry_core = -1;  // a core for the 3D's geometry to run on, on a thread of its own (-1: the game's own, in its thread; the
                             // other cores are as busy in levels, so it's for trying, in options.txt)
};
Options load_options(const std::string &path);
void save_options(const std::string &path, const Options &o);
int wanted_scale(const Options &o);  // the one for the mode the console is in

// Each core's load: the idle time of the core a thread runs on (the system counts it per core, and only tells a thread its own
// core's), taken by a thread of ours that stays on that core.
void core_tick(int core);

struct Readings {
    u32 fps = 0;           // pictures shown a second
    u32 game_fps = 0;      // the DS's own frames a second
    int cpu[3] = {-1, -1, -1};  // percent, per core (-1: not known)
    int gpu = -1, ram = -1;
    u32 mhz[3] = {};       // CPU, GPU, memory
    u64 ram_used = 0, ram_total = 0;
    s32 soc_c = 0, board_c = 0;  // temperatures (degrees), every few seconds
    u32 battery = 0;
};
// once a second (fps and game_fps counted by the caller)
void read(Readings &r, bool with_clocks);
void read_slow(Readings &r);  // temperatures and battery

// the overlay's picture: 1280x720, a pixel r | g << 8 | b << 16 | a << 24 (alpha 0: the game shows through)
struct Picture {
    u32 px[1280 * 720];
    u32 version = 1;
    int x0 = 1280, y0 = 720, x1 = 0, y1 = 0;  // what isn't clear
    bool empty() const { return x1 <= x0; }
};

struct Menu {
    bool open = false;
    int sel = 0;
};
enum Change { NONE = 0, CLOSED = 1, QUIT = 2, SCALE = 4, LAYOUT = 8, LOG = 16, SHOWN = 32 };  // (SHOWN: the menu looks different)
// the menu's buttons (down: pressed this frame); returns what changed
int menu_input(Menu &m, Options &o, u64 down, int layouts);

// draws it again: the readings asked for, the menu if it's open (layout_name: the layout's), and a closing count (seconds, 0: none)
void draw(Picture &p, const Options &o, const Readings &r, const Menu &m, int scale, const char *layout_name, int closing_in);

}  // namespace dsov
