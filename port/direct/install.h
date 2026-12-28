// "Installing" an encrypted file: a decrypted copy of it where the games are looked for. A game (.cia, .3ds, .cxi) becomes a .3ds with its
// program alone; an update or add-on content a .cia with the same contents, not encrypted any more.
#pragma once
#include "title.h"

namespace direct {

struct Installed {
    std::string path;     // the copy
    bool checked = true;  // false: the original didn't match its own list of hashes, so it may be damaged (the copy is made all the same)
};

u64 installed_size(const Dump &d);  // what the copy needs on the card

// Writes it into `folder`, whole or not at all. progress gets bytes; false from it stops
bool install(const Dump &d, const Keys &keys, const std::string &name, const std::string &folder, const Progress &progress, Installed &out, std::string &why);

std::string file_name(const std::string &name);  // a title as a file's name: what a FAT card takes, in ASCII
// A game that is another console's (Dump::inside) becomes the file that one's emulators take, a .gba or a .nds: where that goes
std::string taken_out(const Dump &d, const std::string &name, const std::string &folder);

}  // namespace direct
