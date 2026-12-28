// The games on the card and what each one plays with: its update, its add-on content and its mods, from the files as they are. What
// builder/pipeline.py does when it unpacks a game for a build, here at a game's start and only when something changed.
#pragma once
#include "../card.h"
#include <map>
#include <string>
#include <vector>

#include "mods.h"

namespace direct {

struct Game {
    u64 id = 0;
    std::string name, product;
    std::vector<Dump> base, updates, dlc;  // the best of each first: plain before encrypted, then the newest
    std::vector<Dump> spare;               // encrypted files whose decrypted copy is there too: they can be deleted
    Bytes icon;                            // its SMDH, empty without
    std::vector<u32> picture;              // a DSi game's in its place: 32x32, RGBA
    std::string problem;                   // why it can't be played yet; "" if it can
    Inside inside() const { return base.empty() ? Inside::ctr : base[0].inside; }
    bool encrypted() const { return base.empty() || base[0].encrypted || inside() != Inside::ctr; }  // (not to be played as it is)
    bool to_install() const;               // whether any part needs decrypting
};

struct Folders {
    std::string card = CARD;           // before every path (the tests' is a folder)
    std::string games() const { return card + "/3ds-nx/games"; }
    std::string keys() const { return card + "/3ds-nx/keys"; }
    std::string installed(u64 id) const;  // where the decrypted copies of a game, its update and its add-on content go: its folder in games()
    std::string mods(u64 id) const;       // the ones to choose from: /3ds-nx-mods/<TITLE ID>
    std::string always(u64 id) const;     // the one always on: /3ds-nx/mods/<TITLE ID>
    // where the 3DS files are looked for: the usual folders, and the ones in /3ds-nx/folders.txt, one a line ("usb:/..." for a USB
    // drive's). What was installed, in games(), is looked for besides
    std::vector<std::string> sources() const;
    void add_source(const std::string &path) const;  // one more line there, unless it is in one of them already
    std::string seen() const;             // a mark of the game files there are in the card's folders, by name
    bool same_files(u64 id) const;        // the same ones as when the game was last prepared or looked at (its folder's seen.txt)
    void keep_files(u64 id) const;
};

struct Library {
    Keys keys;
    std::vector<Game> games;         // by name
    std::vector<Dump> alone;         // updates and add-on content of games that aren't there
    std::vector<std::pair<std::string, std::string>> bad;  // files that can't be used: (path, why)
    void scan(const Folders &folders, const Progress &progress = {});
    const Game *find(const std::string &what) const;  // by a file's path, or a title id
};

// what the player chose for a game (games/<title id>/choice.txt)
struct Choice {
    bool update = true, dlc = true;
    bool wide = true;  // the 16:9 patch there is for the game (wide.h), in its code
    std::vector<std::string> mods;  // the ones turned on, in order
    std::map<std::string, std::string> variants;  // the version chosen of a mod that has several
    void load(const Folders &f, u64 id);
    bool save(const Folders &f, u64 id) const;
};

struct Part {
    std::string name;  // "update_romfs.bin", "dlc_XXXXXXXX.romfs"
    Place place;
};

// a game ready to start, or to be translated
struct Title {
    std::string dir;                  // games/<title id>: code.bin, exheader.bin, exefs/
    Place romfs;
    std::vector<Part> parts;
    std::vector<translator::Range> added;                        // code its mods put where the data was
    std::vector<std::pair<std::string, std::string>> modules;    // its mods' CRO modules: (path in the RomFS, file)
    std::vector<std::string> mod_roots, texture_roots;
    std::string say;                                             // what it plays with, for the log
    int wide = 0;                                                // its 16:9 patch: 1 in its code for good, 2 switched while it runs
    std::vector<translator::Source::Switch> switching;           // 2: the patch's words, each address and what it holds when on
    std::vector<u32> switching_off;                              //    and what each holds when off
};

// The game as chosen: its files written to its folder when something changed since the last time (and code.nxm taken away when its code did).
bool prepare(const Game &g, const Choice &c, const Folders &f, const Keys &keys, Title &t, std::string &why);
// The same from what the last prepare left, with no look at anything else: false if a file of the game's changed or isn't there
bool ready(u64 id, const Folders &f, Title &t);

}  // namespace direct
