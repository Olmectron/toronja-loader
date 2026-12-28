// The Game Boy, Game Boy Color and Game Boy Advance games on the card, for the same list as the 3DS's and the DS's (games_menu.cpp).
// There is nothing to prepare in one: port/gba translates the file as it starts.
#pragma once
#include <string>
#include <vector>

#include "home_picture.h"
#include "title.h"

namespace direct {

struct GbGame {
    enum Console { GB, GBC, GBA } console;
    std::string path, name, version;  // the file's name, as far as its first bracket; and the rest: "(USA) (Rev 1)"
    u64 size = 0;
    bool saved = false;               // it has a save
    int states = 0;
    std::vector<u32> icon;            // the middle of the last picture seen of it, side x side, 0xAABBGGRR; empty: not played yet
    int side = 0;
};
constexpr const char *k_no_cartridge = "none";  // in place of a file: an Advance that waits for its program to come by the cable

bool is_gb(const std::string &path);  // by its name; a .7z or .zip too, in one of these consoles' own folders (gba, gbc, gb)
// The ones in the folders where 3DS games are looked for, and in the usual ones for these consoles, by name
std::vector<GbGame> scan_gb(const Folders &folders, const Progress &progress = {});
std::vector<Shot> pictures_of(const Folders &folders, const GbGame &g);  // the ones there are of it: the last one seen, and each saved state's

}  // namespace direct
