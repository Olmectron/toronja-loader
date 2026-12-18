// A game's icon in the Switch's HOME menu (Switch 1): made here (port/direct/home.cpp) and installed on the card.
#pragma once
#include "../direct/home.h"

namespace home_menu {

constexpr char k_keys[] = "sdmc:/switch/prod.keys";  // where Lockpick_RCM leaves the console's own

bool from_icon();                // whether this program was started from one
bool installed(u64 game);        // its 3DS title ID
bool install(const direct::Game &game, std::string &why);
bool remove(u64 game, std::string &why);

}  // namespace home_menu
