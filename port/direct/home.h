// A game's icon for the Switch's HOME menu: an .nsp with a small program (nx-hbloader, home_main.nso) that starts this NRO with the game.
// Its files are encrypted with two keys of the console's owner, read from their prod.keys when one is made.
#pragma once
#include "title.h"

namespace direct {

struct HomeKeys {
    Key header[2], area;  // header_key, key_area_key_application_00
    bool load(const std::string &prod_keys);
};

struct Icon {
    u64 id = 0;                 // the installed title's: home_id()
    std::string name, author;   // UTF-8
    Bytes picture;              // a JPEG, 256x256
    std::string nro, args;      // what it starts: "sdmc:/...", and its arguments (the NRO's path first)
};

struct Nca {
    u8 id[16];
    u8 type;  // 0 meta, 1 program, 3 control
    Bytes file;
};
struct Package {
    std::vector<Nca> contents;  // the meta's last
    Bytes meta;                     // the record of the title (its .cnmt)
    Bytes nsp;
};

u64 home_id(u64 game);  // 01ff3d and the 3DS title's own digits
bool make_package(const Icon &icon, const HomeKeys &keys, Package &out, std::string &why);

}  // namespace direct
