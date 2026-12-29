// What a DS game shows over its picture, as the 3DS games do: the frames a second, the 3D's resolution, the CPU's cores, the GPU's
// and the memory's load (each with its clock), and the options menu (+ and - together). The options are kept per game, in
// sdmc:/3ds-nx/games/<name>/options.txt.
#pragma once
#include <switch.h>
#include "../../card.h"

#include <string>
#include <vector>

namespace layout_editor { class Editor; }
namespace dsov {

struct Options {
    bool show_fps = false;
    bool show_res = false;
    bool show_stats = false;
    int res_handheld = 3, res_docked = 4;  // the 3D picture: times the DS's 256x192 (1 to 6)
    int output = 0;                         // the lines of the picture sent to a television; 0: its own (output_size.h)
    bool detailed_log = false;              // the log's lines every second, rather than every five
    int aspect[2] = {};                     // the proportions of the top screen and of the bottom one (port/switch/aspect.h): 4:3; more of the game than a DS shows where the
                                            // layout has room, in 3D or in flat games too (beyond2d.h); stretched to 16:9
    std::string filter = "-sharp";          // the picture's (port/filters), by its file's name
    int layout = 0;                         // its place in the table (layouts_switch.h), and in the file its name too, which counts more
    std::string layout_name;
    unsigned r3_layouts = ~0u;              // the layouts this game has, a bit each; in the file, the names of those it hasn't
    std::string left_out;
    bool by_name = false;                   // (the file has them so)
    int language = -1;                      // what the game is told the DS is set to (0 Japanese to 5 Spanish); -1: the console's
    int local_play = k_desktop ? 2 : 1;     // the DS's wireless: 0 off, 1 the consoles' own, 2 the same network (runtime/localplay.h)
    bool pointer = false;                   // the right stick moves a pointer over the bottom screen, ZR touches with it
    int pointer_speed = 0;                  // 0 to 2: a stroke thrown at the screen, which some games ask for, is more than the first one's
    // with two players at this console (second.h), what is another matter then:
    int two_layout = 0;                     // of k_two_layouts
#ifdef __SWITCH2__
    int two_res_handheld = 3, two_res_docked = 4;
#else
    int two_res_handheld = 2, two_res_docked = 3;  // (twice as much to draw, in screens half as large)
#endif
    bool pointer2 = false;                  // the second's own pointer
    int geometry_core = -1;  // a core for the 3D's geometry to run on, on a thread of its own (-1: the game's own, in its thread; the
                             // other cores are as busy in levels, so it's for trying, in options.txt)
};
Options load_options(const std::string &path);
void save_options(const std::string &path, const Options &o);
int wanted_scale(const Options &o, int seats = 1);  // the one for the mode the console is in
constexpr int k_two = 4;
inline constexpr const char *k_two_layouts[k_two] = {"Side by side", "One above other", "Top screens large", "Touch screens large"};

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

// The menu: the 3DS games' one (port/switch/ui_switch.h), with the DS's own options
struct Menu {
    bool open = false;
    int section = 0, sel = 0;   // the section (after the last, the two buttons), and the row of it
    bool rows = false;          // the rows have the cursor
    bool close_asked = false, restore_asked = false;
};
// what it shows that isn't an option
struct World {
    std::string game;
    bool filter_refused = false;  // the filter chosen couldn't be compiled
    float ms_filter = 0, ms_all = 0;  // what it takes the GPU now, and what everything does (0: not known yet)
    bool lid = false;           // the DS, closed (the menu changes it)
    int seats = 1;              // the players at this console, each with a DS
    int language_started = 1;   // the language the game was told as it started
    int local_started = 0;      // the local play the game started with: the option's change is the next start's
    std::string link;           // what the DS's wireless is doing, for the row about it ("": nothing to say)
    int share = 0, share_state = 0;  // the screens shown on another console (share_switch.h): which way, off at every start, and how it goes
};
enum Change { NONE = 0, CLOSED = 1, QUIT = 2, SCALE = 4, LAYOUT = 8, LOG = 16, SHOWN = 32, OUTPUT = 64, LINES = 128,
              FILTER = 256, EDIT = 512, NEW = 1024, SHARE = 2048, SEATS = 4096, PADS = 8192 };  // (SHOWN: the
                                            // menu looks different. LINES: the next frame's 2D registers into a file, for a report. EDIT, NEW: the layouts' editor. SEATS: another DS wanted here, or
                                            // one less. PADS: which controller each player has)
// the menu's buttons (down: pressed this frame) or a touch that began at tx, ty (-1: none); returns what changed
int menu_input(Menu &m, Options &o, World &w, u64 down, int tx, int ty);
void menu_opened(Menu &m);  // (from its first section, as the 3DS's)

// What is laid over the game besides the readings
struct Notes {
    int closing_in = 0;             // + and - held: the seconds left (0: none)
    const char *toast = nullptr;    // the layout's name, a moment after the right stick's click
    int hint = -1;                  // how to open the menu, at the start: how far down it has slid (0 to 132), -1: not there
    struct Pointer {
        int x = -1, y = -1;         // (-1: none)
        bool touching = false;
        bool operator!=(const Pointer &o) const { return x != o.x || y != o.y || touching != o.touching; }
    } pointer[2];                   // each player's
};
void draw(Picture &p, const Options &o, const Readings &r, const Menu &m, const World &w, int scale, const Notes &n,
          layout_editor::Editor *editor = nullptr);

int language(const Options &o);  // the one the game is told: the option's, or the console's when the DS has it

}  // namespace dsov
