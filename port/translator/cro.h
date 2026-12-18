// The translator: CRO modules, code a game keeps in its RomFS and loads while it runs (third_party/3dsrecomp/tools/recomp/cro.py, which has the why)
#pragma once
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "guest.h"

namespace translator {

constexpr u32 CRO_BASE = 0x1C000000;  // where the modules' slots begin: a part of the guest's memory nothing else uses (build3ds.py)

struct Cro {
    std::string name;
    std::vector<u8> d;  // the file
    struct Seg {
        u32 off, size, type;  // 0 code, 1 read-only, 2 written, 3 zeros
    };
    std::vector<Seg> segs;
    std::vector<u32> seg_addr;  // where each is, for the analysis
    u32 base = 0;               // its slot

    bool read(std::vector<u8> file);  // false: not one
    u32 h(u32 at) const {  // a word of the file
        u32 v = 0;
        if (at + 4ull <= d.size()) memcpy(&v, &d[at], 4);
        return v;
    }
    std::string text(u32 at) const;
    u32 seg_size(u32 type) const {
        u32 n = 0;
        for (const Seg &s : segs) n += s.type == type ? s.size : 0;
        return n;
    }
    u32 slot_size() const { return (d.size() + seg_size(2) + seg_size(3) + 0x2000 + 0xFFFF) & ~0xFFFFu; }
    bool where(u32 tag, u32 &a) const {
        if ((tag & 15) >= seg_addr.size()) return false;
        return a = seg_addr[tag & 15] + (tag >> 4), true;
    }
};

// the main program's exports and imports (static.crs) and the modules, each at its slot, linked as if all were loaded
struct CroSet {
    bool has_static = false;  // (without it the game has no modules)
    Cro crs;
    std::vector<Cro> mods;                  // by name
    std::unordered_map<u32, u32> patches;   // address -> the word the loader puts there
    std::unordered_set<u32> changing;       // the ones that depend on what is loaded: never read as constants
    std::vector<u32> entries;               // functions the modules' headers and exports name

    // the modules of a game by path in its RomFS
    bool link(std::map<std::string, std::vector<u8>> files, std::string &why);

private:
    void patch(u32 at, u32 type, u32 value, bool fixed);
    void batch(const Cro &m, u32 at, u32 value, bool fixed = false);
    void imports(const Cro &m);
    std::unordered_map<std::string, std::pair<bool, u32>> named;  // every named export: (whether it has an address, it)
};

// the .cro, .crs and the compressed forms of them in the RomFS at `at` in the file, added to `files` (a later RomFS's replace an earlier one's)
bool read_modules(FILE *f, u64 at, std::map<std::string, std::vector<u8>> &files, std::string &why);

// a mod's instead of the ones read (path in the RomFS, file), whatever the case of the path
bool replace_modules(const std::vector<std::pair<std::string, std::string>> &with, std::map<std::string, std::vector<u8>> &files, std::string &why);

}  // namespace translator
