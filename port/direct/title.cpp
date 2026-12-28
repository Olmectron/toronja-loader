#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "title.h"
#include "../readable.h"
#include "install.h"
#include "nds.h"
#include "wide.h"

#include <dirent.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>

#include <algorithm>
#include <map>
#include <set>

#include "patch.h"

namespace direct {
namespace {

std::string upper16(u64 v) {
    char b[17];
    snprintf(b, sizeof b, "%016llX", (unsigned long long)v);
    return b;
}

std::string stamp(const std::string &path) {  // tells a file from another one put in its place
    struct stat st;
    if (stat(path.c_str(), &st)) return "none";
    return std::to_string((long long)st.st_size) + " " + std::to_string((long long)st.st_mtime);
}

// lines of "key=value", values with '|' between their fields (no path on a FAT card has one)
using Lines = std::vector<std::pair<std::string, std::string>>;
Lines read_lines(const std::string &path) {
    Lines v;
    Bytes d;
    if (!read_file(path, d)) return v;
    const std::string s(d.begin(), d.end());
    for (size_t at = 0; at < s.size();) {
        const size_t e = std::min(s.find('\n', at), s.size());
        std::string l = s.substr(at, e - at);
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (const size_t q = l.find('='); q != std::string::npos && l[0] != '#') v.push_back({l.substr(0, q), l.substr(q + 1)});
        at = e + 1;
    }
    return v;
}
std::vector<std::string> fields(const std::string &s) {
    std::vector<std::string> v;
    for (size_t at = 0;;) {
        const size_t e = s.find('|', at);
        v.push_back(s.substr(at, e == std::string::npos ? e : e - at));
        if (e == std::string::npos) return v;
        at = e + 1;
    }
}

// a file of a RomFS by its path, without regard to case
bool romfs_find(const Place &p, const std::string &path, Bytes &to) {
    File f(p.file);
    u8 h[0x28];
    const auto read = [&](u64 at, void *d, size_t n) { return at + n <= p.size && !fseeko(f.f, (off_t)(p.at + at), SEEK_SET) && fread(d, 1, n, f.f) == n; };
    if (!f.f || !read(0, h, sizeof h)) return false;
    const u32 dm = r32(h + 12), fm = r32(h + 28), data = r32(h + 36);
    u32 dir = 0;
    u8 e[0x20];
    for (size_t at = 1;;) {
        const size_t q = path.find('/', at);
        const std::string want = path.substr(at, q == std::string::npos ? q : q - at);
        const bool leaf = q == std::string::npos;
        if (!read(dm + dir, e, 0x18)) return false;
        u32 x = r32(e + (leaf ? 12 : 8));
        for (u32 guard = 0; x != ~0u; x = r32(e + 4)) {
            const u32 head = leaf ? 0x20 : 0x18;
            if (guard++ > 1u << 20 || !read((leaf ? fm : dm) + x, e, head)) return false;
            const u32 n = r32(e + head - 4);
            if (n != want.size() * 2) continue;
            Bytes name(n);
            if (!read((leaf ? fm : dm) + (u64)x + head, name.data(), n)) return false;
            bool same = true;
            for (u32 k = 0; k < n / 2; k++) same &= !name[k * 2 + 1] && tolower(name[k * 2]) == tolower((u8)want[k]);
            if (same) break;
        }
        if (x == ~0u) return false;
        if (leaf) {
            const u64 size = r64(e + 16);
            return size < 256u << 20 && (to.resize((size_t)size), read(data + r64(e + 8), to.data(), to.size()));
        }
        dir = x, at = q + 1;
    }
}

void title_info(const Dump &d, u8 *to) {  // am:app's
    w64(to, d.title_id), w64(to + 8, d.size), w32(to + 16, d.version), w32(to + 20, d.title_type);
}

void list_files(const std::string &dir, std::vector<std::string> &out, int depth) {
    DIR *d = opendir(dir.c_str());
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
        else if (ends_with(n, ".3ds") || ends_with(n, ".cci") || ends_with(n, ".cia") || ends_with(n, ".cxi")) out.push_back(p);
    }
    closedir(d);
    if (depth > 0)
        for (const std::string &p : more) list_files(p, out, depth - 1);
}

}  // namespace

std::string Folders::mods(u64 id) const { return card + "/3ds-nx-mods/" + upper16(id); }
std::string Folders::always(u64 id) const { return card + "/3ds-nx/mods/" + upper16(id); }

std::string Folders::installed(u64 id) const { return games() + "/" + hex16(0x0004000000000000ull | (u32)id); }

std::vector<std::string> Folders::sources() const {
    std::vector<std::string> v;
    for (const char *p : {"/3ds-nx/roms", "/roms/3ds", "/roms/n3ds", "/3ds", "/cias"}) v.push_back(card + p);
    Bytes d;
    if (read_file(card + "/3ds-nx/folders.txt", d)) {
        const std::string s(d.begin(), d.end());
        for (size_t at = 0; at < s.size();) {
            const size_t e = std::min(s.find('\n', at), s.size());
            std::string l = s.substr(at, e - at);
            at = e + 1;
            while (!l.empty() && ((u8)l.back() <= ' ' || l.back() == '/')) l.pop_back();
            if (const size_t eq = l.find('='); eq != l.npos && !l.rfind("folder", 0)) l.erase(0, l.find_first_not_of(" \t", eq + 1));  // ("folder = ...")
#ifdef TORONJA_DESKTOP
            // (a whole path to a folder beside the program is that folder: its games would be found twice, by two names)
            if (l[0] != '#') {
                std::replace(l.begin(), l.end(), '\\', '/');
                char b[4096];
                std::string here = getcwd(b, sizeof b) ? b : "";
                std::replace(here.begin(), here.end(), '\\', '/');
                if (here.size() > 1 && here.back() != '/' && !strncasecmp(l.c_str(), (here + "/").c_str(), here.size() + 1)) l.erase(0, here.size());
            }
#endif
            if (l.rfind(CARD "/", 0) == 0) l = l.substr(sizeof CARD - 1);
            if (l.empty() || l[0] == '#') continue;
            const bool usb = !l.rfind("usb:", 0);
            const bool whole = usb || (l.size() > 2 && l[1] == ':');  // (a PC's "D:/...")
            if (l[0] != '/' && !whole) l = "/" + l;
            if (!whole) l = card + l;
            if (std::none_of(v.begin(), v.end(), [&](auto &x) { return !strcasecmp(x.c_str(), l.c_str()); })) v.push_back(l);
        }
    }
    return v;
}

std::string Folders::seen() const {
    std::vector<std::string> v;
    for (const std::string &p : sources())
        if (p.rfind("usb:", 0)) list_files(p, v, 3);  // (a drive isn't touched for this)
    list_files(games(), v, 1);
    std::sort(v.begin(), v.end());
    u64 h = 0xcbf29ce484222325ull;
    for (const std::string &s : v)
        for (const char &c : s + "\n") h = (h ^ (u8)c) * 0x100000001b3ull;
    return hex16(h);
}
bool Folders::same_files(u64 id) const {
    Bytes d;
    const std::string now = seen();
    return read_file(games() + "/" + hex16(id) + "/seen.txt", d) && std::string(d.begin(), d.end()) == now;
}
void Folders::keep_files(u64 id) const {
    const std::string now = seen();
    if (!same_files(id)) write_file(games() + "/" + hex16(id) + "/seen.txt", now.data(), now.size());
}

void Folders::add_source(const std::string &path) const {
    if (!strncasecmp(path.c_str(), (games() + "/").c_str(), games().size() + 1)) return;  // (what is installed: looked in anyway)
    for (const std::string &s : sources())
        if (!strncasecmp(path.c_str(), s.c_str(), s.size()) && (path.size() == s.size() || path[s.size()] == '/')) return;
    const std::string file = card + "/3ds-nx/folders.txt";
    Bytes d;
    read_file(file, d);
    std::string s(d.begin(), d.end());
    if (!s.empty() && s.back() != '\n') s += '\n';
    s += "folder = " + (path.rfind(card, 0) ? path : path.substr(card.size())) + "\n";
    write_file(file, s.data(), s.size());
}

bool Game::to_install() const {
    return encrypted() || (!updates.empty() && updates[0].encrypted) || std::any_of(dlc.begin(), dlc.end(), [](auto &d) { return d.encrypted; });
}

void Library::scan(const Folders &folders, const Progress &progress) {
    games.clear(), alone.clear(), bad.clear();
    keys = {};
    keys.load(folders.keys());
    std::vector<std::string> files;
    std::set<std::string> seen;
    for (const std::string &p : folders.sources()) list_files(p, files, 3);
    list_files(folders.games(), files, 1);
    std::map<u32, Game> by;  // (a game, its update and its add-on content have the low half of the title id alike)
    std::vector<std::pair<u32, Dump>> rest;
    u64 done = 0;
    for (const std::string &p : files) {
        if (progress && !progress(done++, files.size())) break;
        std::string key = p;
        for (char &c : key) c = (char)tolower((u8)c);
        if (!seen.insert(key).second) continue;
        Dump d;
        std::string why;
        if (!d.open(p, &keys, why) && !d.needs_keys) {
            bad.push_back({p, why});
            continue;
        }
        if (d.kind == Kind::other) {
            bad.push_back({p, "it isn't a game, an update or add-on content"});
            continue;
        }
        if (d.kind == Kind::update || d.kind == Kind::dlc) {
            rest.push_back({d.unique(), std::move(d)});
            continue;
        }
        Game &g = by[d.unique()];
        g.id = d.title_id;
        if (d.needs_keys) g.problem = why;
        g.base.push_back(std::move(d));
    }
    const auto best = [](std::vector<Dump> &v) {
        std::stable_sort(v.begin(), v.end(), [](const Dump &a, const Dump &b) {
            if (a.needs_keys != b.needs_keys) return b.needs_keys;
            return a.version != b.version ? a.version > b.version : a.encrypted < b.encrypted;
        });
    };
    for (auto &[unique, d] : rest) {
        const auto it = by.find(unique);
        if (it == by.end()) alone.push_back(std::move(d));
        else (d.kind == Kind::update ? it->second.updates : it->second.dlc).push_back(std::move(d));
    }
    for (auto &[unique, g] : by) {
        best(g.updates), best(g.dlc);
        std::stable_sort(g.base.begin(), g.base.end(), [](const Dump &a, const Dump &b) {
            return a.needs_keys != b.needs_keys ? b.needs_keys : a.encrypted < b.encrypted;  // (one that can be played as it is first)
        });
        // the add-on content: of the newest version, every file of it (some have its contents in parts), the plain copy of each
        std::vector<Dump> dlc;
        for (Dump &d : g.dlc) {
            const auto same = [&](const Dump &o) { return o.size == d.size && o.contents.size() == d.contents.size(); };
            const auto it = std::find_if(dlc.begin(), dlc.end(), same);
            if (dlc.empty() || (d.version == dlc[0].version && it == dlc.end())) dlc.push_back(std::move(d));
            else if (d.encrypted && d.version == dlc[0].version && !it->encrypted) g.spare.push_back(std::move(d));
        }
        g.dlc.swap(dlc);
        for (auto *v : {&g.base, &g.updates})
            for (const Dump &d : *v)
                if (d.encrypted && !v->front().encrypted && (v == &g.base || d.version == v->front().version)) g.spare.push_back(d);
        const Dump &b = g.base[0];
        if (!b.needs_keys) {
            Ncch n;
            std::string why;
            g.problem.clear();
            if (b.inside == Inside::dsi) {
                NdsGame d;
                if (const SourcePtr s = b.raw(b.first_content(), &keys, why); s && read_nds([&](u64 at, void *to, size_t k) { return s->read(at, to, k); }, d))
                    g.name = d.name, g.picture = d.icon;
                else g.problem = why;
            } else if (b.program(&keys, n, why) && n.exefs("icon", g.icon, why)) g.name = smdh_name(g.icon), g.product = n.product;
            else g.problem = why;
        }
        if (!readable(g.name)) {
            g.name = b.path.substr(b.path.rfind('/') + 1);
            g.name = g.name.substr(0, g.name.rfind('.'));
        }
        if (g.inside() != Inside::ctr && (exists(taken_out(b, g.name, b.path.substr(0, b.path.rfind('/')))) || exists(taken_out(b, g.name, folders.card + "/3ds-nx/roms")))) {
            bad.push_back({b.path, "the game in it is in the list already, taken out of it"});
            continue;
        }
        games.push_back(std::move(g));
    }
    std::sort(games.begin(), games.end(), [](const Game &a, const Game &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
}

const Game *Library::find(const std::string &what) const {
    for (const Game &g : games) {
        if (!strcasecmp(hex16(g.id).c_str(), what.c_str())) return &g;
        for (const auto *list : {&g.base, &g.spare})
            for (const Dump &d : *list)
                if (!strcasecmp(d.path.c_str(), what.c_str())) return &g;
    }
    return nullptr;
}

void Choice::load(const Folders &f, u64 id) {
    *this = {};
    for (const auto &[k, v] : read_lines(f.games() + "/" + hex16(id) + "/choice.txt"))
        if (k == "update") update = v != "0";
        else if (k == "dlc") dlc = v != "0";
        else if (k == "wide") wide = v != "0";
        else if (k == "mod") mods.push_back(v);
        else if (k == "variant" && v.find('|') != std::string::npos) variants[v.substr(0, v.find('|'))] = v.substr(v.find('|') + 1);
}

bool Choice::save(const Folders &f, u64 id) const {
    std::string s = "update=" + std::to_string(update) + "\ndlc=" + std::to_string(dlc) + "\nwide=" + std::to_string(wide) + "\n";
    for (const std::string &m : mods) s += "mod=" + m + "\n";
    for (const auto &[m, v] : variants) s += "variant=" + m + "|" + v + "\n";
    const std::string dir = f.games() + "/" + hex16(id);
    remove((dir + "/title.txt").c_str());  // (so that the next start looks at everything again)
    return make_dirs(dir) && write_file(dir + "/choice.txt", s.data(), s.size());
}

constexpr const char *k_version = "3";  // (2: the 16:9 patch; 3: switched with the layout. A game prepared before is looked at again)

bool ready(u64 id, const Folders &f, Title &t) {
    t = {};
    t.dir = f.games() + "/" + hex16(id);
    const Lines lines = read_lines(t.dir + "/title.txt");
    if (lines.empty() || lines[0].first != "version" || lines[0].second != k_version) return false;
    const auto num = [](const std::string &s) { return strtoull(s.c_str(), nullptr, 10); };
    for (const auto &[k, v] : lines) {
        const auto p = fields(v);
        if (k == "file") {
            if (p.size() != 2 || stamp(p[0]) != p[1]) return false;
        } else if (k == "romfs" && p.size() == 3) {
            t.romfs = {p[0], num(p[1]), num(p[2])};
        } else if (k == "part" && p.size() == 4) {
            t.parts.push_back({p[0], {p[1], num(p[2]), num(p[3])}});
        } else if (k == "added" && p.size() == 2) {
            t.added.push_back({(u32)num(p[0]), (u32)num(p[1])});
        } else if (k == "module" && p.size() == 2) {
            t.modules.push_back({p[0], p[1]});
        } else if (k == "mod") {
            t.mod_roots.push_back(v);
        } else if (k == "textures") {
            t.texture_roots.push_back(v);
        } else if (k == "say") {
            t.say = v;
        } else if (k == "wide") {
            t.wide = atoi(v.c_str());
        } else if (k == "switch" && p.size() == 3) {
            t.switching.push_back({(u32)num(p[0]), (u32)num(p[2])}), t.switching_off.push_back((u32)num(p[1]));
        }
    }
    return exists(t.dir + "/code.bin") && exists(t.dir + "/exheader.bin");
}

bool prepare(const Game &g, const Choice &c, const Folders &f, const Keys &keys, Title &t, std::string &why) {
    // the files it plays with now: an update or add-on content copied since it was prepared is another list
    std::string plays = g.base.empty() ? "" : g.base[0].path, was_found, code_was;
    if (c.update && !g.updates.empty()) plays += "|" + g.updates[0].path;
    if (c.dlc)
        for (const Dump &d : g.dlc) plays += "|" + d.path;
    for (const auto &[k, v] : read_lines(f.games() + "/" + hex16(g.id) + "/title.txt"))
        if (k == "code") code_was = v;
        else if (k == "found") was_found = v;
    if (plays == was_found && ready(g.id, f, t)) return f.keep_files(g.id), true;
    t = {};
    t.dir = f.games() + "/" + hex16(g.id);
    if (g.base.empty()) return why = "the game's own file isn't on the card", false;
    if (g.base[0].encrypted) return why = "it is encrypted: install it first", false;
    if (!make_dirs(t.dir + "/exefs")) return why = "its folder can't be made: is the card full?", false;
    remove((t.dir + "/title.txt").c_str());
    std::vector<std::string> from = {g.base[0].path};
    Ncch base, update;
    if (!g.base[0].program(&keys, base, why)) return false;
    t.romfs = base.romfs();
    t.say = g.base[0].path;
    const Ncch *program = &base;

    // its update: the program and its icon instead of the game's, and its RomFS, which the game reads over its own
    Bytes d(0x18);
    remove((t.dir + "/update_title.bin").c_str());
    if (c.update && !g.updates.empty()) {
        const Dump &u = g.updates[0];
        if (u.encrypted) return why = "its update is encrypted: install it first, or turn the update off", false;
        if (!u.program(&keys, update, why)) return why = "its update: " + why, false;
        program = &update, from.push_back(u.path);
        if (update.romfs()) t.parts.push_back({"update_romfs.bin", update.romfs()});
        title_info(u, d.data());
        if (!write_file(t.dir + "/update_title.bin", d.data(), d.size())) return why = "its files can't be written: is the card full?", false;
        t.say += " + update " + std::to_string(u.version) + " (" + u.path + ")";
    }

    // its add-on content: the RomFS of every content there is, and the records that name them
    for (const char *n : {"/dlc_contents.bin", "/dlc_title.bin", "/dlc_ticket.bin"}) remove((t.dir + n).c_str());
    if (c.dlc && !g.dlc.empty()) {
        Bytes list;
        const Dump &first = g.dlc[0];
        for (size_t k = 0; k < first.contents.size(); k++) {
            const Content &x = first.contents[k];
            u8 r[0x18] = {};
            r[0] = (u8)x.index, r[1] = (u8)(x.index >> 8), r[2] = (u8)x.type, r[3] = (u8)(x.type >> 8), w32(r + 4, x.id), w64(r + 8, x.size);
            for (const Dump &o : g.dlc) {
                if (k >= o.contents.size() || o.contents[k].index != x.index || !o.contents[k].present) continue;
                if (o.encrypted) return why = "its DLC is encrypted: install it first, or turn the DLC off", false;
                Ncch n;
                if (!o.content(k, &keys, n, why)) return why = "its DLC: " + why, false;
                if (!n.place) return why = "its DLC is encrypted: install it first, or turn the DLC off", false;
                if (!n.romfs()) continue;
                char name[24];
                snprintf(name, sizeof name, "dlc_%08x.romfs", x.index);
                t.parts.push_back({name, n.romfs()});
                r[16] = 3;  // owned, and on the card
                break;
            }
            list.insert(list.end(), r, r + 0x18);
        }
        u8 ticket[0x18] = {};
        w64(ticket, first.title_id), w64(ticket + 8, first.ticket_id), w32(ticket + 16, first.ticket_version), w32(ticket + 20, first.ticket_size);
        title_info(first, d.data());
        if (!write_file(t.dir + "/dlc_contents.bin", list.data(), list.size()) || !write_file(t.dir + "/dlc_title.bin", d.data(), d.size()) ||
            !write_file(t.dir + "/dlc_ticket.bin", ticket, sizeof ticket))
            return why = "its files can't be written: is the card full?", false;
        for (const Dump &o : g.dlc) from.push_back(o.path), t.say += " + DLC (" + o.path + ")";
    }

    // its program
    Program p;
    Bytes packed;
    if (!program->exheader(p.exheader, why) || !program->exefs(".code", packed, why)) return false;
    if (packed.empty()) return why = "it has no program", false;
    if (p.exheader[0x0D] & 1) {
        if (!unpack_code(packed, p.code)) return why = "its program can't be unpacked", false;
    } else {
        p.code.swap(packed);
    }
    for (const char *n : {"icon", "banner", "logo"}) {
        Bytes x;
        if (!program->exefs(n, x, why) || (x.empty() && program == &update && !base.exefs(n, x, why))) return false;  // (an update has no banner)
        const std::string to = t.dir + "/exefs/" + n + ".bin";
        if (x.empty()) remove(to.c_str());
        else if (!write_file(to, x.data(), x.size())) return why = "its files can't be written: is the card full?", false;
    }

    // its mods
    std::vector<Mod> all = list_mods(f.mods(g.id), g.id);
    Mod always;
    always.name = "3ds-nx/mods", always.path = f.always(g.id);
    if (exists(always.path)) look_at(always, g.id);
    std::vector<Mod *> on;
    if (always.problem.empty() && (!always.code.empty() || !always.exheader.empty() || !always.modules.empty() || !always.module_patches.empty())) on.push_back(&always);
    for (const std::string &n : c.mods)
        for (Mod &m : all)
            if (m.name == n && !m.zip) {
                if (!m.problem.empty()) return why = "the mod " + m.name + ": " + m.problem, false;
                if (const auto v = c.variants.find(n); v != c.variants.end()) m.variant = v->second;
                on.push_back(&m), t.say += " + " + m.name;
            }
    if (!apply_code(on, p, why)) return why = "the mod " + why, false;
    t.added = p.added;
    {
        std::vector<WideChange> words;
        bool live = false;
        if (c.wide && wide_patch(g.id, p.code, words, live)) {
            t.wide = live ? 2 : 1, t.say += live ? " + 16:9 in its layouts" : " + 16:9";
            for (const WideChange &w : words)
                if (live) t.switching.push_back({w.at, w.now}), t.switching_off.push_back(w.was);
        }
    }
    from.insert(from.end(), p.from.begin(), p.from.end());
    std::map<std::string, std::pair<std::string, std::string>> modules;  // by path in lower case
    const auto low = [](std::string s) {
        for (char &x : s) x = (char)tolower((u8)x);
        return s;
    };
    int made = 0;
    for (Mod *m : on) {
        for (const auto &x : m->modules) modules[low(x.first)] = x, from.push_back(x.second);
        for (const auto &[path, host] : m->module_patches) {
            Bytes was, diff;
            const auto it = modules.find(low(path));
            bool ok = it != modules.end() && read_file(it->second.second, was);
            for (const Part &q : t.parts) ok = ok || (q.name == "update_romfs.bin" && romfs_find(q.place, path, was));
            if (!ok && !romfs_find(t.romfs, path, was)) continue;  // (the runtime says so in the log)
            if (!read_file(host, diff)) return why = "the mod " + m->name + ": " + host + " can't be read", false;
            if (const std::string bad = patch::apply(was, diff); !bad.empty()) return why = "the mod " + m->name + ": " + host + ": " + bad, false;
            const std::string to = t.dir + "/module" + std::to_string(made++) + ".cro";
            if (!write_file(to, was.data(), was.size())) return why = "its files can't be written: is the card full?", false;
            modules[low(path)] = {path, to}, from.push_back(host);
        }
        if (m == &always) continue;  // (the runtime looks there itself)
        if (m->romfs) t.mod_roots.push_back(m->root);
        for (const std::string &r : m->texture_roots) t.texture_roots.push_back(r);
    }
    for (const auto &[key, x] : modules) t.modules.push_back(x);

    // the code file goes away when what it was made from isn't this
    Sha256 h;
    h.add(p.code.data(), p.code.size()), h.add(&p.exheader[0x10], 0x30), h.add(t.added.data(), t.added.size() * sizeof t.added[0]);
    if (!t.switching.empty()) h.add(t.switching.data(), t.switching.size() * sizeof t.switching[0]);
    const std::string was = t.dir + "/code.bin";
    Bytes now;
    const bool same = read_file(was, now) && now == p.code;
    const bool plain = t.added.empty() && t.modules.empty() && t.parts.empty() && t.switching.empty();
    for (const auto &x : t.modules) {
        const std::string s = x.first + stamp(x.second);
        h.add(s.data(), s.size());
    }
    for (const Part &q : t.parts)
        if (q.name == "update_romfs.bin") h.add("update", 6);  // (it may have modules of its own)
    std::string code;
    const Hash r = h.end();
    for (u8 b : r.b) code += "0123456789abcdef"[b >> 4], code += "0123456789abcdef"[b & 15];
    if (code_was != code && !(code_was.empty() && same && plain)) remove((t.dir + "/code.nxm").c_str());
    if ((!same && !write_file(was, p.code.data(), p.code.size())) || !write_file(t.dir + "/exheader.bin", p.exheader.data(), p.exheader.size()))
        return why = "its files can't be written: is the card full?", false;

    std::string s = std::string("version=") + k_version + "\nsay=" + t.say + "\ncode=" + code + "\nfound=" + plays + "\n";
    const auto place = [](const Place &x) { return x.file + "|" + std::to_string(x.at) + "|" + std::to_string(x.size); };
    for (const std::string &x : from) s += "file=" + x + "|" + stamp(x) + "\n";
    if (t.romfs) s += "romfs=" + place(t.romfs) + "\n";
    for (const Part &q : t.parts) s += "part=" + q.name + "|" + place(q.place) + "\n";
    for (const auto &x : t.added) s += "added=" + std::to_string(x.lo) + "|" + std::to_string(x.hi) + "\n";
    for (const auto &x : t.modules) s += "module=" + x.first + "|" + x.second + "\n";
    for (const std::string &x : t.mod_roots) s += "mod=" + x + "\n";
    for (const std::string &x : t.texture_roots) s += "textures=" + x + "\n";
    if (t.wide) s += "wide=" + std::to_string(t.wide) + "\n";
    for (size_t k = 0; k < t.switching.size(); k++)
        s += "switch=" + std::to_string(t.switching[k].at) + "|" + std::to_string(t.switching_off[k]) + "|" + std::to_string(t.switching[k].other) + "\n";
    if (!write_file(t.dir + "/title.txt", s.data(), s.size())) return why = "its files can't be written: is the card full?", false;
    f.keep_files(g.id);
    return true;
}

}  // namespace direct
#endif
