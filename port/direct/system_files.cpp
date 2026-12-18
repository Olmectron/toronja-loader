#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "system_files.h"

#include <dirent.h>
#include <strings.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#ifdef RECOMP_UNIVERSAL
#include "../../third_party/open_system_archives/bad_word_list.app.romfs.h"
#include "../../third_party/open_system_archives/country_list.app.romfs.h"
#include "../../third_party/open_system_archives/mii.app.romfs.h"
#include "../../third_party/open_system_archives/shared_font.app.romfs.h"
#endif

namespace direct {
namespace {

struct AppSource : Source {
    using Source::read;
    File f;
    explicit AppSource(const std::string &p) : f(p) {
        if (f.f && !fseeko(f.f, 0, SEEK_END)) size = (u64)ftello(f.f);
    }
    bool read(u64 at, void *to, size_t n) override {
        return f.f && at + n <= size && !fseeko(f.f, (off_t)at, SEEK_SET) && fread(to, 1, n, f.f) == n;
    }
};

std::vector<std::string> names(const std::string &folder) {
    std::vector<std::string> v;
    if (DIR *const d = opendir(folder.c_str())) {
        while (const dirent *e = readdir(d))
            if (e->d_name[0] != '.') v.push_back(e->d_name);
        closedir(d);
    }
    std::sort(v.begin(), v.end());
    return v;
}

bool is_romfs(const Bytes &d) { return d.size() > 0x28 && r32(d.data()) == 0x28; }  // (a level 3 image: its header's own size)

// a content's RomFS, its level 3 image
bool romfs_of(const std::string &app, const Keys &keys, Bytes &to) {
    constexpr u64 k_most = 32u << 20;
    auto s = std::make_shared<AppSource>(app);
    if (s->size < 0x200 || s->size > k_most) return false;
    if (s->read(0, to, (size_t)s->size) && is_romfs(to)) return true;  // (<n>.app.romfs: one taken out already)
    Ncch n;
    std::string why;
    return open_ncch(s, Place{app, 0, s->size}, &keys, n, why) && n.romfs_size && n.romfs_size <= k_most && n.src->read(n.romfs_at, to, (size_t)n.romfs_size) &&
           is_romfs(to);
}

}  // namespace

int bring_system_files(const Folders &f, const Keys &keys) {
    int made = 0;
    const std::string out = f.card + "/3ds-nx/system_archives";
    for (const char *from : {"/3ds-nx/system_archives", "/3ds-nx/keys", "/3ds-nx", "/gm9/out/3ds-nx", "/gm9/out"})
        for (const char *kind : {"0004009b", "000400db"}) {
            const std::string folder = f.card + from + "/" + kind;
            for (const std::string &low : names(folder)) {
                std::string id = kind + low;
                for (char &c : id) c = (char)tolower((u8)c);
                const std::string to = out + "/" + id + ".romfs";
                if (id.size() != 16 || exists(to)) continue;
                for (const std::string &n : names(folder + "/" + low + "/content")) {
                    Bytes d;
                    if ((!ends_with(n, ".app") && !ends_with(n, ".app.romfs")) || !romfs_of(folder + "/" + low + "/content/" + n, keys, d)) continue;
                    if (make_dirs(out) && write_file(to, d.data(), d.size())) made++;
                    break;
                }
            }
        }
    return made;
}

int put_open_system_files(const std::string &card) {
    int made = 0;
#ifdef RECOMP_UNIVERSAL
    const std::string out = card + "/3ds-nx/system_archives/open";
    const struct {
        const char *id;
        const unsigned char *d;
        size_t n;
    } all[] = {{"0004009b00014002", SHARED_FONT_DATA, SHARED_FONT_DATA_len},
               {"0004009b00010202", MII_DATA, MII_DATA_len},
               {"0004009b00010402", COUNTRY_LIST_DATA, COUNTRY_LIST_DATA_len},
               {"000400db00010302", BAD_WORD_LIST_DATA, BAD_WORD_LIST_DATA_len}};
    for (const auto &a : all) {
        const std::string to = out + "/" + a.id + ".romfs";
        bool same = false;  // (by its size: one cut short by a card taken out is written again)
        if (FILE *f = fopen(to.c_str(), "rb")) {
            same = !fseeko(f, 0, SEEK_END) && (size_t)ftello(f) == a.n;
            fclose(f);
        }
        if (!same && make_dirs(out) && write_file(to, a.d, a.n)) made++;
    }
#else
    (void)card;
#endif
    return made;
}

std::string missing_system_files(const Folders &f) {
    const auto there = [&](const char *id) { return exists(f.card + "/3ds-nx/system_archives/" + id + ".romfs"); };
    std::string s;
    if (!there("0004009b00014002")) s = "shared font";
    if (!there("0004009b00010202")) s += s.empty() ? "Mii data" : " and Mii data";
    return s;
}

}  // namespace direct
#endif
