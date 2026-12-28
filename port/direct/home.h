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
    u64 id = 0;                 // the installed title's: home_id() or home_file_id()
    u64 wireless = 0;           // whose rooms it finds by the console's own wireless (LDN): the ones with the same number
    std::string name, author;   // UTF-8
    Bytes picture;              // a JPEG, 256x256
    std::string nro, args;      // what it starts: CARD "/...", and its arguments (the NRO's path first)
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

u64 home_id(u64 game);                       // 01ff3d and the 3DS title's own digits
u64 home_file_id(const std::string &path);  // 01ff3e and a sum of the file's path: a DS's or a Game Boy's game
bool is_home_id(u64 id);
u64 home_wireless(u64 id);  // Icon::wireless of an icon: a 3DS game's own; the same for every DS and Game Boy one, whatever their files are called
bool make_package(const Icon &icon, const HomeKeys &keys, Package &out, std::string &why);

}  // namespace direct
