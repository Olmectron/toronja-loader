// The filters of a game's picture, the same for 3DS and DS games: three plain ones, the eleven that come with the program (*.glsl here) and any
// other in the card's folder (readme.txt says how one is written). This is their list and their texts; each renderer compiles them, with
// what they can use written before them (pixel(), soft()...) and a main() after.
#pragma once
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <string>
#include <vector>

#include "filter_texts.h"  // (made by the build: filter_texts[] {file, text}, filter_readme)

namespace filters {
enum Plain { SHARP, SMOOTH, WHOLE, PLAIN };
struct Filter {
    std::string file, name, about, text;  // (text: of a file's; none for a plain one)
    int own = -1;                         // its place among the program's own, unless the player changed it: the build may have compiled it
    bool keeps_3d = false;
};

inline std::string read(const std::string &path) {
    std::string s;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return s;
    char b[4096];
    for (size_t n; s.size() < 256 << 10 && (n = fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
    fclose(f);
    return s;
}
inline bool write(const std::string &path, const void *p, size_t n) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(p, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
inline std::string line_of(const std::string &text, const char *what) {
    const size_t at = text.find(std::string("// ") + what + ":");
    if (at == std::string::npos) return "";
    const size_t from = text.find_first_not_of(' ', at + strlen(what) + 4), to = std::min(text.find_first_of("\r\n", at), text.size());
    return from == std::string::npos || from >= to ? "" : text.substr(from, to - from);
}
inline Filter from_text(const std::string &file, const std::string &text) {
    Filter f;
    f.file = file, f.text = text;
    f.name = line_of(text, "name"), f.about = line_of(text, "about");
    if (f.name.empty()) f.name = file.substr(0, file.rfind('.'));
    f.keeps_3d = line_of(text, "3d") == "as it is";
    return f;
}

inline std::vector<Filter> &list() {
    static std::vector<Filter> l;
    return l;
}
inline std::string &folder() {
    static std::string f;
    return f;
}
// its place; 0 (as the picture is without one) if there is none
inline int named(const std::string &file) {
    for (size_t i = 0; i < list().size(); i++)
        if (!strcasecmp(list()[i].file.c_str(), file.c_str())) return (int)i;
    return 0;
}

// What the program itself wrote in the folder: each file and a sum of its text, in ".written". A file that still is as it was written is
// brought up to date by a newer program; one that isn't is the player's, and is left alone
struct Written {
    std::string file;
    unsigned long long sum;
};
inline unsigned long long sum_of(const std::string &text) {
    unsigned long long h = 0xcbf29ce484222325ull;
    for (const char c : text) h = (h ^ (unsigned char)c) * 0x100000001b3ull;
    return h;
}
inline void up_to_date(const std::string &dir, bool made) {
    std::vector<Written> had, now;
    const std::string kept = read(dir + "/.written");
    for (size_t at = 0; at < kept.size();) {  // (a line each: the sum, a space, the name)
        const size_t end = std::min(kept.find('\n', at), kept.size());
        const std::string l = kept.substr(at, end - at);
        if (l.size() > 17 && l[16] == ' ') had.push_back({l.substr(17), strtoull(l.c_str(), nullptr, 16)});
        at = end + 1;
    }
    const auto one = [&](const char *file, const char *text) {
        const std::string path = dir + "/" + file, ours = text, there = made ? "" : read(path);
        const Written w{file, sum_of(ours)};
        if (there == ours) return now.push_back(w);
        const Written *was = nullptr;
        for (const Written &h : had)
            if (h.file == file) was = &h;
        // (a file as we wrote it, or one of ours that the folder never had: a new one, or one the player made. One the player took out stays out)
        if (made || (was && was->sum == sum_of(there)) || (!was && there.empty())) {
            if (write(path, text, ours.size())) now.push_back(w);
        } else if (was) {
            now.push_back(*was);
        }
    };
    one("readme.txt", filter_readme);
    for (const auto &t : filter_texts) one(t.file, t.text);
    std::string out;
    for (const Written &w : now) {
        char b[24];
        snprintf(b, sizeof b, "%016llx ", w.sum);
        out += b + w.file + "\n";
    }
    if (out != kept) write(dir + "/.written", out.data(), out.size());
}

// reads the card's folder, or makes it with the program's own in it
inline void open(const std::string &dir) {
    folder() = dir;
    std::vector<Filter> &l = list();
    l.clear();
    static const char *const k_plain[PLAIN][3] = {{"-sharp", "None", "The picture as it is: whole pixels, their edges blended so that none looks wider than another."},
                                                  {"-smooth", "Smooth", "Colours blended from each pixel to the next."},
                                                  {"-whole", "Whole pixels", "Each point takes the colour of the pixel nearest to it."}};
    for (const auto &p : k_plain) {
        Filter f;
        f.file = p[0], f.name = p[1], f.about = p[2];
        l.push_back(f);
    }
    const int own_n = (int)(sizeof filter_texts / sizeof *filter_texts);
    struct stat st;
    const bool made = stat(dir.c_str(), &st) != 0;
    if (made) mkdir(dir.c_str(), 0777);
    up_to_date(dir, made);
    for (int i = 0; i < own_n; i++) l.push_back(from_text(filter_texts[i].file, filter_texts[i].text)), l.back().own = i;
    std::vector<Filter> more;
    if (DIR *dp = opendir(dir.c_str())) {
        while (const dirent *e = readdir(dp)) {
            const size_t n = strlen(e->d_name);
            if (e->d_name[0] == '.' || n < 6 || strcasecmp(e->d_name + n - 5, ".glsl")) continue;
            const std::string text = read(dir + "/" + e->d_name);
            if (text.find("filter_at") == std::string::npos || !text.compare(0, 8, "#version")) continue;
            const Filter f = from_text(e->d_name, text);
            const int at = named(f.file);
            if (at < PLAIN) more.push_back(f);
            else if (text != l[(size_t)at].text) l[(size_t)at] = f;  // (one of the program's, changed by the player)
        }
        closedir(dp);
    }
    std::sort(more.begin(), more.end(), [](const Filter &a, const Filter &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    l.insert(l.end(), more.begin(), more.end());
}
// a filter's place after another, of all of them (for a row of a menu)
inline int next(int at, int step) {
    const int n = (int)list().size();
    return n ? ((at + step) % n + n) % n : 0;
}
// the same for a 3DS game, whose picture has no plain ones but the first ("" in its options)
inline int next_3ds(int at, int step) {
    do at = next(at, step);
    while (at > 0 && at < PLAIN);
    return at;
}

// What the program's own ask of a Switch 1's graphics chip: ms more than a picture without one, over the whole display. Measured on a console in
// its dock (2026-12-26), and tools/switch/filter_costs.py works out about the same from their code. In the hands it is a little more: the
// chip is 2.5 times slower there, and the display has 2.25 times fewer pixels
struct Cost {
    const char *file;
    float ms;
};
inline constexpr Cost k_costs[] = {{"antenna-cable.glsl", 5.2f}, {"crt.glsl", 5.2f}, {"dot-matrix.glsl", 1.9f}, {"glow.glsl", 8.3f}, {"in-the-shade.glsl", 1.5f}, {"in-the-sun.glsl", 7.2f},
                                   {"lcd.glsl", 0.8f}, {"painting.glsl", 8.4f}, {"scanlines.glsl", 0.3f}, {"smooth-edges.glsl", 10.3f}, {"toy-bricks.glsl", 0.5f}};
inline float cost(int at) {  // 0: it isn't known (the player's own)
    if (at >= 0 && at < (int)list().size() && list()[(size_t)at].own >= 0)
        for (const Cost &c : k_costs)
            if (!strcasecmp(c.file, list()[(size_t)at].file.c_str())) return c.ms;
    return 0;
}
// What it is; for the plain ones, that there can be more too. A menu has seven lines of 45 letters under its rows for all it says of one:
// three of this, two of warning()'s and two of measured()'s
inline std::string about(int at) {
    if (at < 0 || at >= (int)list().size()) return "";
    return list()[(size_t)at].about + (at < PLAIN ? " More of them can be put in 3ds-nx/filters." : "");
}
// What a menu says of one that can make a game slower, by whose game it is; "" for a light one. Only a Switch 1 has so little to spare
enum Games { FOR_3DS, FOR_DS, FOR_GB };
inline std::string warning(int at, Games of) {
#if defined(__SWITCH__) && !defined(__SWITCH2__) && !defined(TORONJA_DESKTOP)
    const float ms = cost(at);
    if (ms < 4) return "";
    char b[160];
    snprintf(b, sizeof b, "%s: about %.0f of the 16.7 ms each picture has. %s", ms >= 7 ? "Heavy" : "Somewhat heavy", ms,
             of == FOR_3DS  ? "A game at its limit slows down."
             : of == FOR_DS ? "Most DS games have room for it."
                            : "The Game Boys have room for it.");
    return b;
#else
    return "";
#endif
}
// What it takes in the game as it is now. filter: the screens' own drawing, all: with the game's (not the menu's), both in ms of the 16.7; 0: not
// measured. near_limit: there is hardly any room left
inline std::string measured(float filter, float all, bool &near_limit) {
    near_limit = all > 14.5f;
    char b[160] = "";
    if (filter > 0 && all > 0) snprintf(b, sizeof b, "Measured now: %.1f of the 16.7 ms, and %.1f with the game's own.", filter, std::max(filter, all));
    else if (all > 0) snprintf(b, sizeof b, "Measured now: %.1f of the 16.7 ms.", all);
    return b;
}
}  // namespace filters
