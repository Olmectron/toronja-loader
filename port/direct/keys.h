// The keys an encrypted 3DS file needs, from what the player's own 3DS gave (the GodMode9 script in tools/direct/3ds-nx-keys.gm9 copies it).
// This program has none of them: it knows only how to tell each one (its SHA-256) among the files in the folder.
#pragma once
#include <map>
#include <string>
#include <vector>

#include "crypto.h"

namespace direct {

struct Keys {
    Key x[0x40], common_y[6];
    bool has_x[0x40] = {}, has_common[6] = {};
    std::map<u64, Key> seeds;  // title id -> its seed

    // every file of a folder looked into: boot9.bin, seeddb.bin, aeskeydb.bin, GodMode9.firm or arm9.mem, whatever their names;
    // and <title id>.dat, a seed alone
    void load(const std::string &folder);
    void look(const std::vector<u8> &file, const std::string &name = "");
    bool any() const { return has_x[0x2C]; }
    std::string missing() const;  // in words, what the folder lacks for any file to be read; "" if nothing

    static Key normal(const Key &x, const Key &y);  // the 3DS's key generator
};

}  // namespace direct
