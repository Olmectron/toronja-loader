// What the way in (main.cpp) and a game being played (play.cpp) share
#pragma once
#include <switch.h>

#include "../../switch/aspect.h"
#include "../../switch/ui_switch.h"
#include "../game.h"
#include "hotkeys.h"
#include "present.h"

namespace app {
using namespace gbx;

constexpr const char *k_base = "sdmc:/3ds-nx";
constexpr const char *k_no_cartridge = "none";  // in place of a game's file

struct Options {  // of all the games (cable: the first versions' "Connect by itself", for those with no choice of their own in Local play)
    int size = 0, layout = 0, aspect = 0, colours = 0, shades = 0, before = 0, grid = 0, fast = 1, fps = 0, stats = 0, slot = 1, resume = 0, cable = 1, single = 0;  // (single: a Joy-Con alone, 0 sideways, 1 upright)
    std::string filter = "-sharp";  // its file (port/filters/filters.h)
    int filter_at = 0;              // its place in the list
    std::string picture[2];         // the one around the game, a file of port/switch/picture.h's folder: a Game Boy's, an Advance's
    Combos keys;                    // (in keys.txt)
};
void save_options(const Options &o);

extern PadState pad;          // any controller
extern u32 *over;             // the menus' picture, k_w x k_h
extern u32 over_version;

// the touch screen, in the menus: a finger that comes down and goes up again without moving
struct Touch {
    int x = -1, y = -1;  // where it was
    bool tapped();       // looked at once a picture
  private:
    bool down = true, still = false;  // (one there from before isn't a tap)
};

double seconds();
void message(const std::string &title, const std::string &text, bool wait);
bool play(const std::string &rom, Options &o);  // false: the GPU stopped, or the console asks the program to end
std::string player_name();    // link.cpp: the console's first user's
void sockets_end();
}  // namespace app
