// The player's pictures around the screens (layouts_switch.h: "picture = frame.png"): read into the 1280x720 everything is laid out in, and
// the holes in them, where the screens go by themselves
#pragma once
#include <string>
#include <vector>

#include "layouts_switch.h"

namespace picture {
struct Picture {
    std::string name;
    std::vector<unsigned> px;  // 1280x720, 0xAABBGGRR; empty: it couldn't be read
    bool clear = false;        // some of it can be seen through
    std::string why;           // what is wrong with it
    unsigned serial = 0;       // another for each one read
};
// a file's (PNG, JPEG, BMP), filling 1280x720 in its own proportions, its middle kept. From sdmc:/3ds-nx/layouts/pictures, or the game's pictures/
Picture load(const std::string &name, const std::string &game_dir);
std::string folder();
bool is_picture(const char *file);  // by its name
bool read(const std::string &path, int &w, int &h, std::vector<unsigned> &px, std::string &why);  // any of them, at its own size
bool decode(const std::string &file, int &w, int &h, std::vector<unsigned> &px);  // the same of one in memory
// The picture the layout on the screen has ("" none), read by a thread of its own: shown() is null until it is there. Three are kept, so
// that the one a thread is drawing isn't written over
void show(const std::string &name, const std::string &game_dir);
const Picture *shown();
std::vector<std::string> list(const std::string &game_dir);  // the names there are, in order
// The holes screens could go in, the largest first: what is seen through; in a picture with nothing like it, large rectangles of one flat colour
struct Hole {
    layouts::Rect r;
    bool clear;
};
std::vector<Hole> holes(const Picture &p);
// The screens put in the holes: one hole, one screen; two, the two (which goes where, by their shapes, sizes and places). False: there were none
bool fit(layouts::Layout &l, const std::vector<Hole> &h);
}  // namespace picture
