// What the desktop build asks of the system it runs on: platform_win.cpp. (Linux's will be another file with these same functions.)
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace desktop {

void open_window();  // the program's window, on a thread of its own, the first time it is needed
bool closing();      // it was closed
void title(const std::string &game);   // what it says ("" for the list of games)
void playing(bool on);                 // a game is on: Escape opens its menu, and is B in the lists
void stay_awake(bool on);

// A picture of the program's own over the whole window, kept in proportion. w x h pixels, red first
void show(const uint32_t *pixels, int w, int h);

// The size of the picture OpenGL draws (its framebuffer 0), whatever the window's: it is enlarged or reduced to it
void surface_size(int w, int h);
void inside(int *w, int *h);           // the window's pixels a 16:9 picture takes
bool display_beat(int64_t *last, int64_t *period);  // the display's last VBlank and the time between two, ns of steady_clock's; false: not known

// The keyboard and the first controller as one: libnx's buttons, the sticks to 32767, and the mouse as a finger on the 1280x720 picture
struct Input {
    uint64_t buttons;
    int lx, ly, rx, ry;
    bool touch;
    int x, y;
    bool upright;  // the console stood up by its key (a PC has no motion sensor)
};
Input input();
// The same for one of two players at this PC: 0 the keyboard and the mouse, with the first controller if there are two; 1 the other
// controller, and the keys keys.txt gives a second player (p2_a = num5...)
Input input_of(int player);
bool has_input(int player);

// Sound, 48 kHz stereo: up to eight pieces queued. finished: the oldest one played, waiting for it (null once closed)
bool sound_open();
void sound_close();
bool sound_add(void *piece, const int16_t *samples, size_t bytes);
void *sound_finished();

// A line of text asked for with a window; false if it was put aside
bool ask_text(const std::string &what, const std::string &ok, size_t most, bool numbers, bool password, std::string &text);
bool ask_folder(std::string &path);    // with '/' between names
std::string bad_place();               // why games can't be played from the folder the program is in; empty if they can
void message(const std::string &text);  // shown until it is put aside

int language();                         // SetLanguage's number, -1 for one it doesn't have
int battery();                          // per cent; 100 with none
long long utc_offset();                 // seconds
int processors();
void memory(uint64_t *used, uint64_t *total);
void sooner(bool on);                   // this thread before the others
void nap(long long ns);                 // a sleep of less than the 1 to 2 ms that the others are good to
[[noreturn]] void again(bool restart);  // the end of the program at once; restart: it opens again, on the list of games

}  // namespace desktop
