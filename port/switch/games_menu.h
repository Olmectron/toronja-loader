// The games on the card, for the NRO with no game inside: the list to choose from, what each one plays with (its update, its DLC, its
// mods), and the installation of encrypted files. docs/universal-nro.md
#pragma once
#include <string>

#include "../direct/title.h"

namespace games_menu {

// The list, until a game is ready to start: its files and its code prepared. Leaves the program with +
void choose(direct::Title &t);
// One game, by its title id or its file's path, with no list: what it needs prepared with the same screens. False with the reason
struct Asked {
    int update = -1, dlc = -1;  // 0 off, 1 on (kept as its choice), -1 as it was
    int wide = -1;              // the same for its 16:9 patch
    bool options = false;       // its options before it starts
};
bool open(const std::string &what, const Asked &asked, direct::Title &t, std::string &why);

}  // namespace games_menu
