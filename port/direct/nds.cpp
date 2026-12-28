#include "nds.h"
#include "../readable.h"

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <set>

namespace direct {
namespace {

// UTF-16 to UTF-8, as far as its end
std::string utf8(const u8 *p, size_t units) {
    std::string s;
    for (size_t i = 0; i < units; i++) {
        u32 c = p[i * 2] | p[i * 2 + 1] << 8;
        if (!c) break;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < units) c = 0x10000 + ((c & 0x3FF) << 10) + ((p[i * 2 + 2] | p[i * 2 + 3] << 8) & 0x3FF), i++;
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) s += (char)(0xC0 | c >> 6), s += (char)(0x80 | (c & 63));
        else if (c < 0x10000) s += (char)(0xE0 | c >> 12), s += (char)(0x80 | (c >> 6 & 63)), s += (char)(0x80 | (c & 63));
        else s += (char)(0xF0 | c >> 18), s += (char)(0x80 | (c >> 12 & 63)), s += (char)(0x80 | (c >> 6 & 63)), s += (char)(0x80 | (c & 63));
    }
    return s;
}

void list_nds(const std::string &dir, std::vector<std::string> &out, int depth) {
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
        else if (is_nds(n)) out.push_back(p);
    }
    closedir(d);
    if (depth > 0)
        for (const std::string &p : more) list_nds(p, out, depth - 1);
}

}  // namespace

bool is_nds(const std::string &file) { return file.size() > 4 && !strcasecmp(file.c_str() + file.size() - 4, ".nds"); }

bool read_nds(const std::string &path, NdsGame &g) {
    const size_t cut = path.rfind('/') + 1;  // (0 without one)
    g = {path, path.substr(cut, path.size() - cut - 4), "", {}};
    FILE *const f = fopen(path.c_str(), "rb");
    if (!f) return false;
    const bool good = read_nds([f](u64 at, void *to, size_t n) { return !fseeko(f, (off_t)at, SEEK_SET) && fread(to, 1, n, f) == n; }, g);
    fclose(f);
    return good;
}

bool read_nds(const std::function<bool(u64 at, void *to, size_t n)> &read, NdsGame &g) {
    u8 h[0x200], b[0x840];
    const bool good = read(0, h, sizeof h);
    const u32 at = good ? h[0x68] | h[0x69] << 8 | h[0x6A] << 16 | (u32)h[0x6B] << 24 : 0;
    const bool banner = at && read(at, b, sizeof b);
    for (int k = 0; k < 4 && good && isalnum(h[0x0C + k]); k++) g.code += (char)h[0x0C + k];
    if (!banner || !(b[0] | b[1] << 8)) return good;
    // the icon: 4x4 tiles of 8x8, four bits a pixel, the first of its 16 colours clear
    g.icon.assign(32 * 32, 0);
    for (int i = 0; i < 32 * 32; i++) {
        const int x = (i / 64 % 4) * 8 + i % 8, y = i / 64 / 4 * 8 + i / 8 % 8, k = b[0x20 + i / 2] >> (i & 1) * 4 & 15;
        const u32 c = b[0x220 + k * 2] | b[0x221 + k * 2] << 8, r = c & 31, gr = c >> 5 & 31, bl = c >> 10 & 31;
        if (k) g.icon[y * 32 + x] = 0xFF000000u | (bl << 3 | bl >> 2) << 16 | (gr << 3 | gr >> 2) << 8 | (r << 3 | r >> 2);
    }
    // its title in English: the name in one line or two, the maker in the last
    std::vector<std::string> lines{""};
    for (const char c : utf8(b + 0x340, 128))
        if (c == '\n') lines.push_back("");
        else if (c != '\r') lines.back() += c;
    for (std::string &l : lines) {
        while (!l.empty() && l.back() == ' ') l.pop_back();
        l.erase(0, std::min(l.find_first_not_of(' '), l.size()));
    }
    lines.erase(std::remove(lines.begin(), lines.end(), ""), lines.end());
    if (lines.size() > 1) g.by = g.maker = lines.back(), lines.pop_back();
    std::string name;
    for (const std::string &l : lines) name += (name.empty() ? "" : " ") + l;
    if (readable(name)) g.name = name;
    if (!readable(g.by)) g.by.clear(), g.maker.clear();
    return true;
}

std::vector<NdsGame> scan_nds(const Folders &folders, const Progress &progress) {
    std::vector<std::string> files;
    for (const std::string &p : folders.sources()) list_nds(p, files, 3);
    for (const char *p : {"/roms/nds", "/roms/ds", "/nds", "/roms"}) list_nds(folders.card + p, files, 2);
    std::set<std::string> seen;
    std::vector<NdsGame> v;
    u64 done = 0;
    for (const std::string &p : files) {
        if (progress && !progress(done++, files.size())) break;
        std::string key = p;
        for (char &c : key) c = (char)tolower((u8)c);
        NdsGame g;
        if (seen.insert(key).second && read_nds(p, g)) v.push_back(std::move(g));
    }
    // Two files of one game (a translation, a hack, another region) have the same banner: each says its file's name then
    std::stable_sort(v.begin(), v.end(), [](const NdsGame &a, const NdsGame &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    for (size_t i = 0; i < v.size();) {
        size_t j = i + 1;
        while (j < v.size() && !strcasecmp(v[j].name.c_str(), v[i].name.c_str())) j++;
        if (j - i > 1)
            for (; i < j; i++) v[i].maker = v[i].path.substr(v[i].path.rfind('/') + 1);
        i = j;
    }
    return v;
}

}  // namespace direct
