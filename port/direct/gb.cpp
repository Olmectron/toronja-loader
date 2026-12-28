#include "gb.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>

#include "../gba/names.h"

namespace direct {
namespace {

std::string lower(std::string s) {
    for (char &c : s) c = (char)tolower((u8)c);
    return s;
}
// the console whose folder a file is in (roms/gba/...), -1 in one that may have others' games too
int console_of_folder(const std::string &path) {
    const std::string l = lower(path) + "/";
    return l.find("/gba/") != l.npos ? GbGame::GBA : l.find("/gbc/") != l.npos ? GbGame::GBC : l.find("/gb/") != l.npos ? GbGame::GB : -1;
}
void list_gb(const std::string &dir, std::vector<std::string> &out, int depth) {
    DIR *const d = opendir(dir.c_str());
    if (!d) return;
    std::vector<std::string> more;
    while (const dirent *e = readdir(d)) {
        const std::string n = e->d_name, p = dir + "/" + n;
        if (n[0] == '.') continue;
        bool sub;
#ifdef DT_DIR
        if (e->d_type == DT_DIR || e->d_type == DT_REG) sub = e->d_type == DT_DIR;
        else
#endif
        {
            struct stat st;
            sub = !stat(p.c_str(), &st) && S_ISDIR(st.st_mode);
        }
        if (sub) more.push_back(p);
        else if (is_gb(p)) out.push_back(p);
    }
    closedir(d);
    if (depth > 0)
        for (const std::string &p : more) list_gb(p, out, depth - 1);
}
// a folder's names, without capitals (the card doesn't tell them apart)
std::set<std::string> names_in(const std::string &dir) {
    std::set<std::string> v;
    if (DIR *const d = opendir(dir.c_str())) {
        while (const dirent *e = readdir(d)) v.insert(lower(e->d_name));
        closedir(d);
    }
    return v;
}
bool pixels(FILE *f, Shot &s) {
    s.px.resize((size_t)s.w * s.h);
    if (fread(s.px.data(), 4, s.px.size(), f) != s.px.size()) return s.px.clear(), false;
    for (u32 &p : s.px) p |= 0xFF000000u;
    return true;
}
// the last picture a game showed (port/gba/game.cpp's last.bin: its size, then its pixels)
bool last_picture(const std::string &file, Shot &s) {
    FILE *const f = fopen(file.c_str(), "rb");
    if (!f) return false;
    u32 size[2] = {};
    const bool good = fread(size, 4, 2, f) == 2 && size[0] >= 16 && size[0] <= 256 && size[1] >= 16 && size[1] <= 256;
    s.w = (int)size[0], s.h = (int)size[1];
    const bool there = good && pixels(f, s);
    fclose(f);
    return there;
}
// a saved state's (game.cpp's Game::state_save: a mark, its size in one word and its pixels, at the end)
bool state_picture(const std::string &file, Shot &s) {
    FILE *const f = fopen(file.c_str(), "rb");
    if (!f) return false;
    u32 mark[2] = {};
    const bool there = !fseek(f, -(long)(s.w * s.h * 4 + 8), SEEK_END) && fread(mark, 4, 2, f) == 2 && mark[0] == 0x50584247 &&
                       mark[1] == ((u32)s.w | (u32)s.h << 16) && pixels(f, s);
    fclose(f);
    return there;
}

}  // namespace

bool is_gb(const std::string &path) { return gbx::rom_name(path) || (gbx::archive_file(path) && console_of_folder(path) >= 0); }

std::vector<GbGame> scan_gb(const Folders &folders, const Progress &progress) {
    std::vector<std::string> files;
    for (const std::string &p : folders.sources()) list_gb(p, files, 3);
    for (const char *p : {"/roms", "/gba", "/gbc", "/gb"}) list_gb(folders.card + p, files, 3);
    const std::string base = folders.card + "/3ds-nx";
    const std::set<std::string> played = names_in(base + "/gba"), saves[2] = {names_in(base + "/saves/gb"), names_in(base + "/saves/gba")};
    std::set<std::string> seen;
    std::vector<GbGame> v;
    u64 done = 0;
    for (const std::string &p : files) {
        if (progress && !progress(done++, files.size())) break;
        const std::string low = lower(p);
        if (!seen.insert(low).second) continue;
        GbGame g;
        g.path = p;
        const std::string file = p.substr(p.rfind('/') + 1), stem = file.substr(0, file.rfind('.'));
        g.console = gbx::archive_file(p) ? (GbGame::Console)console_of_folder(p) : low.back() == 'a' || gbx::ends_with(low, ".agb") ? GbGame::GBA : low.back() == 'c' ? GbGame::GBC : GbGame::GB;
        const size_t cut = std::min(stem.find(" ("), stem.find(" ["));
        g.name = cut && cut != stem.npos ? stem.substr(0, cut) : stem;
        if (g.name.size() < stem.size()) g.version = stem.substr(g.name.size() + 1);
        struct stat st = {};
        if (!stat(p.c_str(), &st)) g.size = (u64)st.st_size;
        const std::string name = gbx::short_name(p);
        g.saved = saves[g.console == GbGame::GBA].count(name + ".sav") != 0;
        if (played.count(name)) {
            const std::string dir = base + "/gba/" + name;
            for (const std::string &n : names_in(dir)) g.states += n.size() == 10 && !n.rfind("state", 0) && n[5] >= '1' && n[5] <= '9' && gbx::ends_with(n, ".bin");
            if (Shot s; last_picture(dir + "/last.bin", s)) {  // (its middle, as large a square as there is in it)
                const int side = std::min(s.w, s.h), x0 = (s.w - side) / 2, y0 = (s.h - side) / 2;
                g.icon.resize((size_t)side * side), g.side = side;
                for (int y = 0; y < side; y++) std::copy_n(&s.px[(size_t)(y0 + y) * s.w + x0], side, &g.icon[(size_t)y * side]);
            }
        }
        v.push_back(std::move(g));
    }
    std::stable_sort(v.begin(), v.end(), [](const GbGame &a, const GbGame &b) {
        const int c = strcasecmp(a.name.c_str(), b.name.c_str());
        return c ? c < 0 : strcasecmp(a.version.c_str(), b.version.c_str()) < 0;
    });
    return v;
}

std::vector<Shot> pictures_of(const Folders &folders, const GbGame &g) {
    const std::string dir = folders.card + "/3ds-nx/gba/" + gbx::short_name(g.path);
    std::vector<Shot> v;
    Shot s;
    s.what = "The last thing seen of it";
    if (last_picture(dir + "/last.bin", s)) v.push_back(s);
    for (int k = 1; k <= 9; k++) {
        s = Shot();
        s.what = "Its saved state " + std::to_string(k), s.w = g.console == GbGame::GBA ? 240 : 160, s.h = g.console == GbGame::GBA ? 160 : 144;
        if (state_picture(dir + "/state" + std::to_string(k) + ".bin", s)) v.push_back(s);
    }
    return v;
}

}  // namespace direct
