// A game being played, whichever of the consoles it is for: what a frontend needs, and its files.
//   <base>/saves/gba/<name>.sav, <base>/saves/gb/<name>.sav   the cartridge's own memory (as other programs keep it, clock too)
//   <base>/gba/<name>/                                       learned.bin (code found while playing), state<n>.bin, exact.txt, local_play.txt, last.bin (the last
//                                                             picture), log.txt, options.txt
#pragma once
#include "gb.h"
#include "gba.h"
#include "wide.h"

#include <algorithm>
#include <memory>

namespace gbx {

// A cartridge's image in memory; several machines may have the same one
struct Cartridge {
    u8 *p = nullptr;
    u32 size = 0, id = 0, crc = 0;  // id: for its states; crc: the same file on another console?
    bool advance = false;
    std::string path;
    Cartridge() = default;
    Cartridge(const Cartridge &) = delete;
    ~Cartridge();
};
std::shared_ptr<Cartridge> cartridge_open(const std::string &path, std::string *err);
// the file of that sum on this card, wherever games are kept; `path`: where it is on the console that asks; `most`: seconds for the looking
std::shared_ptr<Cartridge> cartridge_find(const std::string &base, u32 crc, u32 size, const std::string &path, double most = 1e9);
// one whose image comes from elsewhere: its memory, to be filled; then what is known of it (false: it isn't that file, whole)
std::shared_ptr<Cartridge> cartridge_room(u32 size);
u32 crc_more(u32 crc, const u8 *p, size_t n);  // (0 at first)
bool cartridge_filled(Cartridge &c, u32 crc, u32 wanted, const std::string &path);
std::shared_ptr<Cartridge> cartridge_none();  // an Advance with none: it waits for a program (cable.h)

// One console of either kind
struct Machine {
    std::shared_ptr<Cartridge> cart;
    std::unique_ptr<Gba> a;
    std::unique_ptr<Gb> b;

    std::unique_ptr<Wide> wide;                      // more than its screen shows (wide.h)
    void widen(int w, int h);                        // 0: no
    bool start(std::shared_ptr<Cartridge> c, const std::vector<u8> &save, bool translate, const std::string &learned, std::string *err);
    void stop();
    std::vector<u8> state() const;                   // all of it, as it is
    // false: of another cartridge or version. linked: to go on a cable, with the transfer it has under way
    bool set_state(const std::vector<u8> &v, bool linked = false);
    u64 sum() const;                                 // of what matters: are two the same?
    void set_keys(u32 k) { a ? gba_keys(*a, k) : gb_keys(*b, k & 0xff); }
    void mute(bool on) { (a ? a->blip : b->blip).quiet = on; }  // for good: nobody hears this one
    void skip(bool on) { a ? a->skip_picture = on : b->skip_picture = on; }
};

struct Game : Machine {
    bool advance = false, color = false;
    int w = 240, h = 160;
    double rate = 59.7275;     // its frames a second
    int local_play = -1;       // the cable to other consoles: 0 off, 1 their local wireless, 2 the network they are on (kept with the game: local_play.txt); -1: nothing chosen
    bool exact = false;        // an Advance game run as the console itself does, cycle by cycle (kept with the game: exact.txt)
    std::string rom_path, name, dir, save_path;

    static std::string short_name(const std::string &path);          // plain letters and digits, from the file's
    static bool is_rom(const std::string &file);
    void files(const std::string &rom, const std::string &base);     // the names of its files (and their folders made)
    void files_none(const std::string &base);                        // no cartridge
    bool open(std::string *err, bool translate = true);
    void close();                                                    // (what is to be kept is written)
    void reset();
    void frame(u32 keys, bool skip = false);                         // K_*; skip: no picture
    const u32 *picture() const { return advance ? gba_picture(*a) : gb_picture(*b); }
    int audio(s16 *out, int most) { return advance ? gba_audio(*a, out, most) : gb_audio(*b, out, most); }
    void simulate(bool on);                                          // `exact`, now and the next times
    void play_by(int how);                                           // `local_play`, the same; -1: as if nothing had been chosen
    void colours(int how, int shades);                               // how: 0 plain, 1 as on its own screen; shades: a Game Boy game's
    bool translated() const { return advance ? a->rec != nullptr : b->rec != nullptr; }
    void stats();

    // saved states: 1 to 9 the player's, k_auto the one written on closing, k_undo what was there before the last one loaded
    enum { k_auto = 0, k_undo = 10 };
    std::string state_path(int slot) const { return dir + "/state" + std::to_string(slot) + ".bin"; }
    bool state_there(int slot) const;
    s64 state_time(int slot) const;                                  // when it was written (0: none)
    bool state_save(int slot);
    bool state_load(int slot);
    std::vector<u32> state_picture(int slot) const;                  // w x h; empty: none
    void flush(bool now);                                            // the save written, if it changed (and has rested a moment)
};
constexpr int k_shades = 7;
extern const char *const shade_names[k_shades];

std::vector<u8> file_read(const std::string &path, size_t most = ~(size_t)0);
bool file_write(const std::string &path, const std::vector<std::pair<const void *, size_t>> &parts);  // (whole, or as it was)

}  // namespace gbx
