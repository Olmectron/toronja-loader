// The player's own folders in the list of games: a name, and the games put in it. Nothing moves on the card.
//
// sdmc:/3ds-nx/groups.txt (folders.txt is where the games are looked for):
//     [Racing]
//     0004000000F00800             a 3DS's game, by its title id
//     sdmc:/3ds-nx/roms/kart.gba   another console's, by its file
#pragma once
#include <algorithm>
#include <cstdio>
#include <string>
#include <strings.h>
#include <vector>

#include "../card.h"

namespace games_list {
struct Folder {
    std::string name;
    std::vector<std::string> games;
};

class Folders {
public:
    std::vector<Folder> all;  // by name

    void load() {
        all.clear();
        FILE *const f = fopen(path(), "r");
        if (!f) return;
        char b[1024];
        while (fgets(b, sizeof b, f)) {
            std::string l = b;
            while (!l.empty() && (unsigned char)l.back() <= ' ') l.pop_back();
            if (l.size() > 2 && l[0] == '[' && l.back() == ']') make(l.substr(1, l.size() - 2), false);
            else if (!l.empty() && l[0] != '#' && !all.empty()) all.back().games.push_back(l);
        }
        fclose(f);
        sort();
    }
    bool save() const {
        const std::string part = std::string(path()) + ".new";
        FILE *const f = fopen(part.c_str(), "w");
        if (!f) return false;
        fputs("# the folders in the list of games: each one's name, and its games under it (a title id, or a file)\n", f);
        for (const Folder &d : all) {
            fprintf(f, "[%s]\n", d.name.c_str());
            for (const std::string &g : d.games) fprintf(f, "%s\n", g.c_str());
        }
        if (fclose(f)) return false;
        remove(path());
        return !rename(part.c_str(), path());
    }
    int find(const std::string &name) const {
        for (size_t k = 0; k < all.size(); k++)
            if (!strcasecmp(all[k].name.c_str(), name.c_str())) return (int)k;
        return -1;
    }
    // the folder a game is in, "" if none
    std::string of(const std::string &game) const {
        for (const Folder &d : all)
            if (std::find(d.games.begin(), d.games.end(), game) != d.games.end()) return d.name;
        return "";
    }
    void make(const std::string &name, bool sorted = true) {
        if (find(name) >= 0) return;
        all.push_back({name, {}});
        if (sorted) sort();
    }
    void put(const std::string &game, const std::string &name) {  // "": in none
        for (Folder &d : all) d.games.erase(std::remove(d.games.begin(), d.games.end(), game), d.games.end());
        if (const int k = name.empty() ? -1 : find(name); k >= 0) all[(size_t)k].games.push_back(game);
    }
    void call(int k, const std::string &name) { all[(size_t)k].name = name, sort(); }
    void drop(int k) { all.erase(all.begin() + k); }

    // what a name can't have, and still be read back
    static std::string clean(std::string s) {
        for (char &c : s)
            if ((unsigned char)c < ' ' || c == '[' || c == ']') c = ' ';
        s.erase(0, std::min(s.find_first_not_of(' '), s.size()));
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }

private:
    static const char *path() { return CARD "/3ds-nx/groups.txt"; }
    void sort() {
        std::stable_sort(all.begin(), all.end(), [](const Folder &a, const Folder &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    }
};
}  // namespace games_list
