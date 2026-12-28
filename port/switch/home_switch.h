// A game's icon in the Switch's HOME menu (Switch 1): made here (port/direct/home.cpp) and installed on the card.
#pragma once
#include "../direct/home.h"

namespace home_menu {

constexpr char k_keys[] = CARD "/switch/prod.keys";  // where Lockpick_RCM leaves the console's own

bool from_icon();                // whether this program was started from one
struct Shortcut {
    u64 id;                     // the icon's own title: direct::home_id() or home_file_id()
    std::string name, author, game;  // game: what --game is given, a 3DS game's title ID or a file's path
};
std::string author(const direct::Bytes &smdh);  // who made a 3DS game, by its icon's file
bool installed(u64 id);
bool install(const Shortcut &s, const std::vector<unsigned> &picture, std::string &why);  // picture: home_picture.h's icon_of()
bool remove(u64 id, std::string &why);

}  // namespace home_menu
