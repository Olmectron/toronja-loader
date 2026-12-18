// A game's mods on the card, in the layouts the tool takes (builder/mods.py, which has the why of each rule): a folder, or a .zip that is
// unpacked to one, with luma/titles/<title id>/ or its contents (code.bin, code.ips, code.bps, exheader.bin, romfs/), an emulator's
// (exefs/, romfs_ext/), or a texture pack (tex1_*.png, pack.json).
#pragma once
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "dump.h"
#include "../translator/translate.h"

namespace direct {

struct Mod {
    std::string name;                        // its folder's, or its .zip's without the ending
    std::string path;                        // the folder, or the .zip still to be unpacked
    bool zip = false;
    std::string root;                        // the folder that has romfs/, romfs_ext/ or the code; "" if it is only textures
    std::string code, exheader;              // files, "" without
    bool romfs = false;
    std::vector<std::string> texture_roots;  // folders
    size_t textures = 0;
    std::vector<std::pair<std::string, std::string>> modules;         // (path in the RomFS, file): .cro and .crs, the code some games keep there
    std::vector<std::pair<std::string, std::string>> module_patches;  // the same, for .ips and .bps to them
    std::vector<std::string> variants;       // versions side by side (folders, relative to path): the code says which, or the player
    std::string variant;                     // the one the player chose
    std::vector<std::string> files;          // every file, relative to path
    std::string problem;                     // why it can't be used, in words
    bool changes_code() const { return !code.empty() || !exheader.empty() || !modules.empty() || !module_patches.empty() || variants.size() > 1; }
    bool to_choose() const;                  // versions side by side, and nothing in them says which is for this game
    std::string kinds() const;               // what it has, in words
};

// what is in <mods>/<TITLE ID>/: a mod for each folder and .zip, by name
std::vector<Mod> list_mods(const std::string &folder, u64 title_id);
// one folder's parts. The .zip of a mod needs unpack() first
void look_at(Mod &m, u64 title_id);

using Progress = std::function<bool(u64 done, u64 total)>;  // false: stop
// the .zip unpacked beside it, as a folder of its name
bool unpack(Mod &m, const Progress &progress, std::string &why);

// the program with the mods' code over it, in order
struct Program {
    Bytes code, exheader;
    std::vector<translator::Range> added;  // code a mod put where the data was
    std::vector<std::string> from;         // the files of the mods it came from
};
bool apply_code(std::vector<Mod *> mods, Program &p, std::string &why);

}  // namespace direct
