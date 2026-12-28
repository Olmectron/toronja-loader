// The pictures of a game's box there are on the net, for its icon in the HOME menu. A 3DS's and a DS's come from GameTDB, by the four letters
// of the game's code; a Game Boy's, which GameTDB doesn't have, from the libretro-thumbnails collection on GitHub: it has them by the full
// name of each release, and which release a file is, its code and its sum say, in libretro's lists.
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "title.h"

namespace direct {

struct CoverOf {
    enum Console { GB, GBC, GBA, DS, N3DS } console = GB;
    std::string code;  // four letters; "" if it has none
    u32 crc = 0;       // a Game Boy's: its file's sum
    std::string name;  // a Game Boy's: its file's name, without its extension
};
struct Cover {
    std::string what, file;  // for the player: "Its box, in French"; a PNG or a JPEG, as it came
};
// get: a file by https, and what the server said of it (200: here it is). 0: nothing came, and why
using Get = std::function<int(const std::string &host, const std::string &path, std::string &body, std::string &why)>;
// Each picture as it comes, no two the same. go_on: false stops it. How many there were
int find_covers(const CoverOf &g, const Get &get, const std::function<bool()> &go_on, const std::function<void(Cover &&)> &found, std::string &why);

// A Game Boy's game's one picture for the list: its box's, or its title screen's if there is no box. 1: here it is; 0: the collection has none;
// -1: it couldn't be asked (the net, or a server that is busy), and why
int first_cover(const CoverOf &g, const Get &get, const std::function<bool()> &go_on, std::string &file, std::string &why);

// The names a Game Boy's game can be under in the collection, the likeliest first: those of that sum, of that code, and of that title (of the
// file's name, if there is no other). list: a console's, as clrmamepro has them: thousands of games, and go_on false stops it
std::vector<std::string> cover_names(const std::string &list, const CoverOf &g, const std::function<bool()> &go_on = nullptr);

std::string png_of(int w, int h, const std::vector<unsigned> &px);  // a picture (0xAABBGGRR) as a PNG file; "" if it can't be made

// What a server answers, as it comes
struct HttpAnswer {
    int status = 0;
    std::string body;           // when it is done: as it was before it was packed
    bool done = false, bad = false;
    bool keep = false;          // the server waits for another request
    void take(const char *p, size_t n);
    void closed();              // no more will come
private:
    std::string raw;
    size_t at = 0, size = 0;    // what comes next in raw; its body's
    bool head = false, chunks = false, sized = false, gzip = false;
    void finish();
};

}  // namespace direct
