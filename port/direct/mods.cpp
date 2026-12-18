#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "mods.h"

#include <dirent.h>
#include <sys/stat.h>
#include <zlib.h>

#include <algorithm>
#include <set>

#include "patch.h"

namespace direct {
namespace {

std::string lower(std::string s) {
    for (char &c : s)
        if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}
std::vector<std::string> split(const std::string &s) {
    std::vector<std::string> v;
    for (size_t at = 0;;) {
        const size_t e = s.find('/', at);
        v.push_back(s.substr(at, e == std::string::npos ? e : e - at));
        if (e == std::string::npos) return v;
        at = e + 1;
    }
}
std::string join(const std::vector<std::string> &v, size_t n) {
    std::string s;
    for (size_t k = 0; k < n; k++) s += (k ? "/" : "") + v[k];
    return s;
}
std::string under(const std::string &a, const std::string &b) { return a.empty() ? b : b.empty() ? a : a + "/" + b; }
bool is_tid(const std::string &s) { return s.size() == 16 && s.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos; }
bool is_texture(const std::string &low) { return low == "pack.json" || (low.rfind("tex1_", 0) == 0 && ends_with(low, ".png")); }
bool is_code(const std::string &low) { return low == "code.bin" || low == "code.ips" || low == "code.bps"; }
bool is_patch(const std::string &low) { return ends_with(low, ".ips") || ends_with(low, ".bps"); }
bool is_dir(const std::string &p) {
    struct stat st;
    return !stat(p.c_str(), &st) && S_ISDIR(st.st_mode);
}

void walk(const std::string &dir, const std::string &rel, std::vector<std::string> &out, int depth = 0) {
    DIR *d = depth < 32 ? opendir(dir.c_str()) : nullptr;
    if (!d) return;
    while (const dirent *e = readdir(d)) {
        const std::string n = e->d_name;
        if (n[0] == '.') continue;
#ifdef DT_DIR
        const bool sub = e->d_type == DT_DIR || (e->d_type != DT_REG && is_dir(dir + "/" + n));
#else
        const bool sub = is_dir(dir + "/" + n);
#endif
        if (sub) walk(dir + "/" + n, under(rel, n), out, depth + 1);
        else out.push_back(under(rel, n));
    }
    closedir(d);
}

// the built-in part from one of the mod's versions
void use(Mod &m, const std::string &root) {
    const std::string at = root.empty() ? "" : root + "/";
    m.root = under(m.path, root), m.code.clear(), m.exheader.clear(), m.romfs = false, m.modules.clear(), m.module_patches.clear();
    for (const std::string &f : m.files) {
        if (f.compare(0, at.size(), at)) continue;
        std::string own = f.substr(at.size()), low = lower(own);
        const std::string host = m.path + "/" + f;
        const bool ext = low.rfind("romfs_ext/", 0) == 0;
        if (ext || low.rfind("romfs/", 0) == 0) {
            if (ext && !is_patch(low)) continue;
            m.romfs = true;
            own = own.substr(ext ? 9 : 5), low = low.substr(ext ? 9 : 5);  // (from its "/")
            if (ext) own.resize(own.size() - 4), low.resize(low.size() - 4);
            if (ends_with(low, ".cro") || ends_with(low, ".crs") || ends_with(low, ".cro.p") || ends_with(low, "cro.sarc"))
                (ext ? m.module_patches : m.modules).push_back({own, host});
            continue;
        }
        if (low.rfind("exefs/", 0) == 0) low = low.substr(6);
        if (is_code(low) && m.code.empty()) m.code = host;
        if (low == "exheader.bin") m.exheader = host;
    }
}

bool pick(Mod &m, const Bytes &code, std::string &why) {  // of several versions, the one made for this code: a code.bps says which
    if (m.variants.size() < 2) return true;
    std::string best = m.variant;
    bool any = std::find(m.variants.begin(), m.variants.end(), best) != m.variants.end();
    if (any) return use(m, best), true;
    for (const std::string &v : m.variants) {
        use(m, v);
        Bytes p;
        if (!ends_with(m.code, ".bps") || !read_file(m.code, p) || p.size() < 16 || r32(&p[p.size() - 12]) != patch::crc32(code.data(), code.size())) continue;
        const auto worse = [](const std::string &s) { return std::make_pair(lower(s).find("citra") != std::string::npos, s.size()); };
        if (!any || worse(v) < worse(best)) best = v, any = true;
    }
    use(m, any ? best : m.variants[0]);
    if (!any) return why = m.name + " has " + std::to_string(m.variants.size()) + " versions, and the one to use has to be chosen: turn it on again in the game's options", false;
    return true;
}

// ARM code a mod added in [lo, hi), where the data grew: pieces with enough unconditional instructions, joined, each ending at its last return
std::vector<translator::Range> code_ranges(const Bytes &code, u32 base, u32 lo, u32 hi) {
    const auto word = [&](u32 a) { return a - base + 4ull <= code.size() ? r32(&code[a - base]) : 0; };
    const auto ends = [](u32 w) { return w == 0xE12FFF1E || (w & 0xFFFF8000) == 0xE8BD8000 || w == 0xE49DF004 || w >> 24 == 0xEA; };
    std::vector<translator::Range> runs, out;
    for (u32 a = lo & ~0xFFu; a < hi; a += 0x100) {
        u32 some = 0, arm = 0;
        for (u32 x = std::max(a, lo); x < std::min(a + 0x100, hi); x += 4)
            if (const u32 w = word(x)) some++, arm += w >> 28 == 0xE;
        if (some < 8 || arm * 10 < some * 4) continue;
        const u32 from = std::max(a, lo);
        if (!runs.empty() && (s64)from - (s64)runs.back().hi <= 0x400) runs.back().hi = std::min(from + 0x100, hi);
        else runs.push_back({from, std::min(from + 0x100, hi)});
    }
    for (const auto &r : runs) {
        u32 first = 0, last = 0;
        for (u32 x = r.lo; x < std::min(r.hi + 0x100, hi); x += 4) {
            const u32 w = word(x);
            if (w && !first) first = x;
            if (ends(w)) last = x;
        }
        if (first && last >= first) out.push_back({first, last + 4});
    }
    return out;
}

}  // namespace

bool Mod::to_choose() const {
    if (variants.size() < 2) return false;
    for (const std::string &f : files)
        if (ends_with(lower(f), "code.bps")) return false;
    return true;
}

std::string Mod::kinds() const {
    std::string s;
    const auto add = [&](const char *t) { s += std::string(s.empty() ? "" : ", ") + t; };
    if (zip) return "a .zip, to be unpacked";
    if (!problem.empty()) return problem;
    if (!code.empty() || !exheader.empty() || variants.size() > 1) add("code");
    if (romfs) add("files");
    if (textures) add("textures");
    return s;
}

void look_at(Mod &m, u64 title_id) {
    const std::string tid = hex16(title_id);
    m.files.clear(), m.texture_roots.clear(), m.variants.clear(), m.problem.clear(), m.root.clear(), m.textures = 0;
    walk(m.path, "", m.files);
    std::sort(m.files.begin(), m.files.end());
    std::set<std::string> other, packs, pictures;
    std::vector<std::string> rest;
    for (const std::string &f : m.files) {
        const auto parts = split(f);
        if (!is_texture(lower(parts.back()))) {
            rest.push_back(f);
            continue;
        }
        size_t id = parts.size();
        for (size_t k = 0; k + 1 < parts.size(); k++)
            if (is_tid(parts[k])) id = k;
        if (id < parts.size() && lower(parts[id]) != tid) {
            other.insert(parts[id]);
            continue;
        }
        m.textures += lower(parts.back()) != "pack.json";
        if (id < parts.size()) packs.insert(join(parts, id + 1));
        else if (lower(parts.back()) == "pack.json") packs.insert(join(parts, parts.size() - 1));
        else pictures.insert(join(parts, parts.size() - 1));
    }
    const auto inside = [](const std::string &a, const std::string &b) { return b.empty() || a == b || a.rfind(b + "/", 0) == 0; };
    std::vector<std::string> tops;  // (no root inside another)
    for (const std::string &p : packs)
        if (std::none_of(tops.begin(), tops.end(), [&](auto &t) { return inside(p, t); })) tops.push_back(p);
    std::vector<std::string> loose;  // pictures outside of them: what their folders have in common
    for (const std::string &p : pictures) {
        if (std::any_of(tops.begin(), tops.end(), [&](auto &t) { return inside(p, t); })) continue;
        const auto v = split(p);
        if (loose.empty()) loose = v;
        size_t k = 0;
        while (k < loose.size() && k < v.size() && loose[k] == v[k]) k++;
        loose.resize(k);
        if (loose.empty()) loose = {""};
    }
    if (!loose.empty()) tops.push_back(join(loose, loose.size()));
    if (m.textures)
        for (const std::string &t : tops) m.texture_roots.push_back(under(m.path, t));

    // what goes over the game: luma/titles/<title id>/, or a folder with its contents
    std::set<std::string> mine;
    bool ids = false;
    for (const std::string &f : rest) {
        const auto parts = split(f);
        for (size_t k = 0; k + 1 < parts.size(); k++)
            if (is_tid(parts[k])) ids = true, lower(parts[k]) == tid ? (void)mine.insert(join(parts, k + 1)) : (void)other.insert(parts[k]);
    }
    std::set<std::string> found;
    bool plugin = false;
    for (const std::string &f : rest) {
        plugin |= ends_with(f, ".3gx");
        if (ids && std::none_of(mine.begin(), mine.end(), [&](auto &t) { return inside(f, t); })) continue;
        const auto parts = split(f);
        bool in = false;
        for (size_t k = 0; k + 1 < parts.size() && !in; k++)
            if (const std::string d = lower(parts[k]); d == "romfs" || d == "romfs_ext") in = true, found.insert(join(parts, k));
        const std::string last = lower(parts.back());
        if (!in && (is_code(last) || last == "exheader.bin"))
            found.insert(join(parts, parts.size() - (parts.size() > 1 && lower(parts[parts.size() - 2]) == "exefs" ? 2 : 1)));
    }
    std::vector<std::string> roots(found.begin(), found.end());
    std::stable_sort(roots.begin(), roots.end(), [](auto &a, auto &b) { return a.size() < b.size(); });
    bool apart = roots.size() > 1;
    for (size_t a = 0; a < roots.size(); a++)
        for (size_t b = a + 1; b < roots.size(); b++) apart &= !inside(roots[b], roots[a]);
    if (!apart && roots.size() > 1) roots.resize(1);
    m.variants = roots;
    m.files = rest;
    if (!roots.empty()) use(m, roots[0]);
    if (roots.empty() && !m.textures) {
        if (plugin) m.problem = "a Luma plugin (.3gx): it changes the game while it runs, which can't work here";
        else if (!other.empty()) m.problem = "it is for another game, region or version (" + *other.begin() + ")";
        else m.problem = "no mod files in it";
    }
}

std::vector<Mod> list_mods(const std::string &folder, u64 title_id) {
    std::vector<Mod> v;
    std::set<std::string> names;
    for (bool zips : {false, true})
        if (DIR *d = opendir(folder.c_str())) {
            while (const dirent *e = readdir(d)) {
                Mod m;
                m.name = e->d_name, m.path = folder + "/" + m.name;
                if (m.name[0] == '.' || ends_with(m.name, ".part")) continue;
                const bool dir = is_dir(m.path);
                if (dir == zips || (!dir && !ends_with(m.name, ".zip"))) continue;
                if (zips) m.zip = true, m.name.resize(m.name.size() - 4);
                if (!names.insert(lower(m.name)).second) continue;
                if (!zips) look_at(m, title_id);
                v.push_back(std::move(m));
            }
            closedir(d);
        }
    std::sort(v.begin(), v.end(), [](const Mod &a, const Mod &b) { return lower(a.name) < lower(b.name); });
    return v;
}

bool unpack(Mod &m, const Progress &progress, std::string &why) {
    File z(m.path);
    Bytes tail, list;
    if (!z.f) return why = "it can't be opened", false;
    fseeko(z.f, 0, SEEK_END);
    const u64 size = (u64)ftello(z.f);
    const auto read = [&](u64 at, Bytes &to, size_t n) { return to.resize(n), !fseeko(z.f, (off_t)at, SEEK_SET) && fread(to.data(), 1, n, z.f) == n; };
    const size_t look = (size_t)std::min<u64>(size, 0x10000 + 22);
    if (look < 22 || !read(size - look, tail, look)) return why = "it isn't a .zip", false;
    size_t e = look - 22;
    while (e && r32(&tail[e]) != 0x06054B50) e--;
    if (r32(&tail[e]) != 0x06054B50) return why = "it isn't a .zip, or it is cut short", false;
    const u32 count = tail[e + 10] | tail[e + 11] << 8, list_size = r32(&tail[e + 12]), list_at = r32(&tail[e + 16]);
    if (count == 0xFFFF || list_at == ~0u) return why = "it is too large a .zip: unpack it on a computer", false;
    if ((u64)list_at + list_size > size || !read(list_at, list, list_size)) return why = "it is damaged", false;
    const std::string to = m.path.substr(0, m.path.size() - 4), part = to + ".part";
    if (!make_dirs(part)) return why = "its folder can't be made: is the card full?", false;
    u64 total = 0, done = 0;
    const auto u16at = [](const u8 *p) { return (u32)(p[0] | p[1] << 8); };
    Bytes in(1 << 20), out(1 << 20), head;
    for (int pass = 0; pass < 2; pass++)
        for (size_t at = 0, k = 0; k < count; k++) {
            if (at + 46 > list.size() || r32(&list[at]) != 0x02014B50) return why = "it is damaged", false;
            const u8 *p = &list[at];
            const u32 method = u16at(p + 10), want = r32(p + 16), packed = r32(p + 20), plain = r32(p + 24), n = u16at(p + 28), from = r32(p + 42);
            at += 46 + n + u16at(p + 30) + u16at(p + 32);
            if (at > list.size() + 0ull) return why = "it is damaged", false;
            if (!pass) {
                total += plain;
                continue;
            }
            std::string name((const char *)p + 46, n);
            for (char &c : name)
                if (c == '\\') c = '/';
                else if (strchr("<>:\"|?*", c) || (u8)c < 0x20 || ((u8)c >= 0x80 && !(p[9] & 8))) c = '_';
            const auto parts = split(name);
            if (name.empty() || name.back() == '/' || name[0] == '/' || std::find(parts.begin(), parts.end(), "..") != parts.end() || lower(parts[0]) == "__macosx") continue;
            if (method != 0 && method != 8) return why = name + " is packed in a way this doesn't know: unpack it on a computer", false;
            if (p[8] & 1) return why = "it has a password: unpack it on a computer", false;
            if (parts.size() > 1 && !make_dirs(part + "/" + join(parts, parts.size() - 1))) return why = "its folders can't be made", false;
            if (!read(from, head, 30)) return why = "it is damaged", false;
            fseeko(z.f, (off_t)(from + 30ull + u16at(&head[26]) + u16at(&head[28])), SEEK_SET);
            File o(part + "/" + name, "wb");
            if (!o.f) return why = name + " can't be written", false;
            z_stream s = {};
            if (method) inflateInit2(&s, -15);
            uLong crc = crc32(0, nullptr, 0);
            u64 left = packed, made = 0;
            int r = Z_OK;
            bool written = true;
            while (written && (method ? r != Z_STREAM_END : left > 0)) {
                if (!s.avail_in && left) {
                    const size_t m = fread(in.data(), 1, (size_t)std::min<u64>(left, in.size()), z.f);
                    if (!m) break;
                    left -= m, s.next_in = in.data(), s.avail_in = (uInt)m;
                }
                const u8 *d = in.data();
                size_t m = s.avail_in;
                if (method) {
                    s.next_out = out.data(), s.avail_out = (uInt)out.size();
                    r = inflate(&s, Z_NO_FLUSH);
                    if (r != Z_OK && r != Z_STREAM_END) break;
                    d = out.data(), m = out.size() - s.avail_out;
                } else {
                    s.avail_in = 0;
                }
                written = fwrite(d, 1, m, o.f) == m;
                crc = crc32(crc, d, (uInt)m), made += m, done += m;
                if (progress && !progress(done, total)) {
                    if (method) inflateEnd(&s);
                    return why = "stopped", false;
                }
            }
            if (method) inflateEnd(&s);
            if (!written || fflush(o.f)) return why = name + " can't be written: is the card full?", false;
            if (made != plain || crc != want) return why = name + " is damaged in the .zip", false;
        }
    if (rename(part.c_str(), to.c_str())) return why = "its folder can't be renamed", false;
    m.path = to, m.zip = false;
    return true;
}

bool apply_code(std::vector<Mod *> mods, Program &p, std::string &why) {
    const u32 old_data = r32(&p.exheader[0x38]);
    bool code = false, header = false;
    for (Mod *m : mods) {
        if (!pick(*m, p.code, why)) return false;
        Bytes d;
        if (!m->exheader.empty()) {
            if (!read_file(m->exheader, d) || (d.size() != 0x400 && d.size() != 0x800)) return why = m->name + ": its exheader.bin isn't one", false;
            memcpy(&p.exheader[0x10], &d[0x10], 0x30);  // (the layout alone: the rest stays the game's)
            p.from.push_back(m->exheader), header = true;
        }
        if (!m->code.empty()) {
            if (!read_file(m->code, d)) return why = m->name + ": " + m->code + " can't be read", false;
            if (ends_with(m->code, ".bin")) p.code.swap(d);
            else if (const std::string bad = patch::apply(p.code, d); !bad.empty()) return why = m->name + ": " + bad, false;
            p.from.push_back(m->code), code = true;
        }
    }
    if (!code && !header) return true;
    u8 *const ex = p.exheader.data();
    const u32 base = r32(ex + 0x10), start = (r32(ex + 0x14) + r32(ex + 0x24)) * 0x1000;
    if (code) {  // the bss its code reaches into becomes data
        const u32 data = r32(ex + 0x38), bss = r32(ex + 0x3C);
        size_t n = p.code.size();
        while (n && !p.code[n - 1]) n--;
        if (bss && n > (u64)start + data) {
            const u32 whole = data + bss;
            if (n > (u64)start + whole) return why = "the modded code is longer than its data and bss: the mod may be for another version", false;
            w32(ex + 0x34, (whole + 0xFFF) / 0x1000), w32(ex + 0x38, whole), w32(ex + 0x3C, 0);
        }
    }
    const u32 data = r32(ex + 0x38);
    if (p.code.size() >= start && p.code.size() < (u64)start + data && header) p.code.resize(start + data);  // (zeros: what was the bss)
    if (p.code.size() < (u64)start + data) return why = "the modded code is shorter than its header says: the mod may be for another version", false;
    if (data > old_data) {
        const u32 at = r32(ex + 0x30);
        p.added = code_ranges(p.code, base, at + old_data, at + data);
    }
    return true;
}

}  // namespace direct
#endif
