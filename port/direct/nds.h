// The DS games on the card: their .nds files and what each one's banner says of it, for the same list as the 3DS's (games_menu.cpp).
// There is nothing to prepare in one: port/ds plays the file as it is.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "title.h"

namespace direct {

struct NdsGame {
    std::string path, name, maker;  // (the file's name when its banner says none)
    std::string by;                 // the banner's maker, also when two of a name have their files' in its place
    std::string code;               // its four letters
    std::vector<u32> icon;          // 32x32, RGBA (0: clear); empty without
};

bool is_nds(const std::string &file);                      // by its name
bool read_nds(const std::string &path, NdsGame &g);        // its banner. False: not a DS game's file
// The same from wherever it is; g's names are there already, for a banner that says none
bool read_nds(const std::function<bool(u64 at, void *to, size_t n)> &read, NdsGame &g);
// The ones in the folders where 3DS games are looked for, and in the usual ones for the DS's, by name
std::vector<NdsGame> scan_nds(const Folders &folders, const Progress &progress = {});

}  // namespace direct
