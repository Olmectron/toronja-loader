// What a Game Boy's, Color's or Advance's file is called, and the folder and the save it has: for the player (game.cpp) and for the list
// of games (port/direct/gb.cpp)
#pragma once
#include <ctype.h>
#include <string.h>
#include <strings.h>

#include <string>

namespace gbx {
inline bool ends_with(const std::string &f, const char *e) {
    const size_t n = strlen(e);
    return f.size() > n && !strcasecmp(f.c_str() + f.size() - n, e);
}
inline bool rom_name(const std::string &f) {
    for (const char *e : {".gba", ".gbc", ".gb", ".sgb", ".agb"})
        if (ends_with(f, e)) return true;
    return false;
}
inline bool archive_file(const std::string &f) { return ends_with(f, ".7z") || ends_with(f, ".zip"); }
// plain letters and digits, from the file's
inline std::string short_name(const std::string &path) {
    const size_t s = path.find_last_of('/');
    std::string base = s == std::string::npos ? path : path.substr(s + 1), out;
    base = base.substr(0, base.rfind('.'));
    // (all of it, what is in brackets too: two versions of a game don't share a save)
    for (char ch : base) {
        const char l = (char)tolower((unsigned char)ch);
        if ((l >= 'a' && l <= 'z') || (l >= '0' && l <= '9')) out += l;
        else if (!out.empty() && out.back() != '-') out += '-';
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    if (out.size() > 80) out.resize(80);
    return out.empty() ? "game" : out;
}
}  // namespace gbx
