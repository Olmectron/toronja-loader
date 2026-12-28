// 3DS files on the card as their owner dumped them: .3ds/.cci (a card's image), .cxi/.app (one program) and .cia (a title to install), plain or
// encrypted. What tools/extract_game.py, builder/dumps.py and builder/decrypt.py do on the PC. The layouts are 3dbrew's.
#pragma once
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "keys.h"

namespace direct {

using Bytes = std::vector<u8>;

inline u32 r32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
inline u64 r64(const u8 *p) { return r32(p) | (u64)r32(p + 4) << 32; }
inline u16 b16(const u8 *p) { return (u16)(p[0] << 8 | p[1]); }  // (a CIA's ticket and TMD: big endian)
inline u32 b32(const u8 *p) { return (u32)b16(p) << 16 | b16(p + 2); }
inline u64 b64(const u8 *p) { return (u64)b32(p) << 32 | b32(p + 4); }
inline void w32(u8 *p, u32 v) { for (int k = 0; k < 4; k++) p[k] = (u8)(v >> 8 * k); }
inline void w64(u8 *p, u64 v) { w32(p, (u32)v), w32(p + 4, (u32)(v >> 32)); }

// Bytes to be read at a place: a part of a file, with what encrypts it taken off
struct Source {
    u64 size = 0;
    virtual ~Source() = default;
    virtual bool read(u64 at, void *to, size_t n) = 0;
    bool read(u64 at, Bytes &to, size_t n) { return to.resize(n), read(at, to.data(), n); }
};
using SourcePtr = std::shared_ptr<Source>;

struct File {
    FILE *f;
    std::string path;
    explicit File(const std::string &p, const char *mode = "rb") : f(fopen(p.c_str(), mode)), path(p) {}
    ~File() { if (f) fclose(f); }
    File(const File &) = delete;
};

// where something is, plain, in a file: what the runtime reads in place
struct Place {
    std::string file;
    u64 at = 0, size = 0;
    explicit operator bool() const { return size; }
};

// A program or a content (NCCH): its parts, read plain
struct Ncch {
    SourcePtr src;       // the whole of it, its header with "not encrypted" set
    u8 header[0x200];    // as it is stored
    u64 program_id = 0;
    std::string product;
    bool encrypted = false;
    Place place;         // the NCCH in its file, when nothing encrypts it
    u64 exefs_at = 0, exefs_size = 0, romfs_at = 0, romfs_size = 0;  // romfs: the level 3 image. 0: it has none
    void decrypt(u64 at, u8 *to, size_t n) const;  // what is encrypted of n bytes read from raw (Dump) at `at`; nothing if it isn't
    bool exheader(Bytes &to, std::string &why) const;
    // an ExeFS file by name (".code" comes as it is stored), checked against its hash. `to` empty: it has none
    bool exefs(const char *name, Bytes &to, std::string &why) const;
    Place romfs() const { return romfs_size && place ? Place{place.file, place.at + romfs_at, romfs_size} : Place{}; }
};

enum class Kind { game, demo, update, dlc, other };
// What a game of the 3DS's shop is inside: a 3DS's own, a Game Boy Advance's (its cartridge as the program's code), or a DSi's (its card's image,
// which its .cia holds in place of the 3DS's kind of program). The last two aren't played from there: install() takes the game out.
enum class Inside { ctr, gba, dsi };

struct Content {
    u32 id = 0;
    u16 index = 0, type = 0;
    u64 size = 0, at = 0;
    bool present = false;
    u8 hash[32] = {};
};

struct Dump {
    std::string path;
    Kind kind = Kind::other;
    Inside inside = Inside::ctr;
    u64 title_id = 0;
    u16 version = 0;
    bool cia = false, encrypted = false;
    u64 size = 0;
    std::vector<Content> contents;   // a CIA's
    u32 title_type = 0x40;
    u64 ticket_id = 0;
    u16 ticket_version = 0;
    u32 ticket_size = 0;

    // Reads the headers. False with why: not such a file, or one `keys` can't read (needs_keys then)
    bool open(const std::string &path, const Keys *keys, std::string &why);
    bool needs_keys = false;

    // content `n` of contents (or the game's partition, 0), opened
    bool content(size_t n, const Keys *keys, Ncch &out, std::string &why) const;
    size_t first_content() const;                                       // the first there is: a game's program
    bool program(const Keys *keys, Ncch &out, std::string &why) const;  // it, opened
    SourcePtr raw(size_t n, const Keys *keys, std::string &why) const;  // the same with only the CIA's own encryption taken off

    u32 unique() const { return (u32)title_id; }  // a game's, its update's and its DLC's
    std::vector<u64> partitions;                  // a card's image: (offset, size) of each of its 8
    u64 key_at = 0;                               // where the ticket's title key is (the file's offset)
    u8 key_index = 0;
};

bool open_ncch(SourcePtr src, const Place &place, const Keys *keys, Ncch &out, std::string &why, bool *needs_keys = nullptr);
bool unpack_code(const Bytes &in, Bytes &out);
u32 crc16(const u8 *p, size_t n);  // (a DS card's own checks)
std::string smdh_name(const Bytes &smdh);  // the English (else the Japanese) short name, UTF-8
bool write_file(const std::string &path, const void *d, size_t n);  // whole or not at all
bool read_file(const std::string &path, Bytes &to);
bool exists(const std::string &path);
bool make_dirs(const std::string &path);  // a folder and the ones above it
std::string hex16(u64 v);                 // 16 digits, lower case
bool ends_with(const std::string &s, const char *end);  // without regard to case

}  // namespace direct
