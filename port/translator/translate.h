// A 3DS program translated on the console (or the PC) to the file the universal NRO loads: games/<game>/code.nxm (port/switch/game_module.h).
// The C++ twin of third_party/3dsrecomp/tools/recomp with the AArch64 backend, its assembler and linker, and tools/switch/make_module.py.
// docs/universal-nro.md has the why.
#pragma once
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

namespace translator {

constexpr uint32_t k_translator = 3;  // of the code this writes: a file written by another one is written again

struct Range {
    uint32_t lo, hi;
    bool has(uint32_t a) const { return a >= lo && a < hi; }
};

struct Source {
    const uint8_t *code = nullptr;  // code.bin: text, rodata and data one after another, each at its page
    uint32_t code_size = 0;
    uint32_t text = 0, text_size = 0, text_pages = 0, ro = 0, ro_size = 0, data = 0, data_size = 0;  // (the exheader's)
    // where the code keeps to no calling convention, besides what the translator finds (safe_ranges.txt)
    const Range *safe = nullptr;
    uint32_t safe_count = 0;
    // code a mod put where the data was (info.json's extra_texts): in order, apart. Safe too
    const Range *added = nullptr;
    uint32_t added_count = 0;
    // its RomFS (the level 3 image), read for the modules some games keep there; and its update's, which the game reads first
    struct RomFs {
        std::FILE *file = nullptr;
        uint64_t at = 0;
    } romfs, update;
    // words of the code that are changed while the game runs (a 16:9 patch turned on and off with the layout): each one's address and
    // the other word it can hold. A literal among them is read from memory each time, and a plain register instruction is translated
    // both ways, the one that runs chosen by what the word holds then
    struct Switch {
        uint32_t at, other;
    };
    const Switch *switching = nullptr;
    uint32_t switching_count = 0;
    // a mod's modules instead of the ones there: each one's path in the RomFS and its file
    std::vector<std::pair<std::string, std::string>> modules;
};

struct Report {
    uint32_t modules = 0;
    uint32_t functions = 0, interpreted = 0;  // (interpreted: the ones it can't translate, left to the runtime's interpreter)
    uint64_t instructions = 0, bytes = 0;     // the file's size
    double find_ms = 0, analyse_ms = 0, emit_ms = 0, write_ms = 0;
};

struct Options {
    uint32_t interface_hash = 0;       // game_module::Header's
    int threads = 1;
    void (*on_thread)(int) = nullptr;  // called first in each thread but the caller's (1, 2...): the console's choice of core
    std::atomic<int> *progress = nullptr;  // 0 to 100
};

// A word that, as an instruction, can be switched while the game runs (Source::switching): always run, a plain operation between
// registers or with a number, no flags set, pc nowhere in it
inline bool switchable(uint32_t w) {
    const uint32_t op = w >> 21 & 15;
    return w >> 28 == 14 && (w & 0x0C000000) == 0 && !(w & 0x00100000) && !(op >= 8 && op <= 11) && (w >> 12 & 15) != 15 &&
           (w >> 16 & 15) != 15 && ((w & 0x02000000) || ((w & 15) != 15 && (w & 0x90) != 0x90));
}

// Writes `out` (through a .tmp beside it). False with the reason in `why`.
bool translate(const Source &src, const std::string &out, const Options &opt, Report &report, std::string &why);

}  // namespace translator
