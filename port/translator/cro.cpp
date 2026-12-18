#if defined(RECOMP_UNIVERSAL) || defined(TRANSLATOR_PC)
#define _FILE_OFFSET_BITS 64
#include "cro.h"

#include <zlib.h>

#include <algorithm>

namespace translator {

std::string Cro::text(u32 at) const {
    std::string s;
    while (at < d.size() && d[at]) s += (char)d[at++];
    return s;
}

bool Cro::read(std::vector<u8> file) {
    d = std::move(file);
    if (d.size() < 0x138 || memcmp(&d[0x80], "CRO0", 4)) return false;
    name = text(h(0xC0));
    for (u32 k = 0; k < std::min(h(0xCC), 16u); k++) {
        const u32 at = h(0xC8) + 12 * k;
        segs.push_back({h(at), h(at + 4), h(at + 8)});
    }
    return true;
}

void CroSet::patch(u32 at, u32 type, u32 value, bool fixed) {
    if (type == 3) value -= at;
    else if (type != 2 && type != 38) return;
    patches[at] = value;
    if (!fixed) changing.insert(at);
}

void CroSet::batch(const Cro &m, u32 at, u32 value, bool fixed) {
    for (u32 a; at + 12ull <= m.d.size(); at += 12) {
        if (m.where(m.h(at), a)) patch(a, m.d[at + 4], value + m.h(at + 8), fixed);
        if (m.d[at + 5]) break;
    }
}

void CroSet::imports(const Cro &m) {
    u32 v;
    const auto find = [&](const std::string &n) {
        const auto it = named.find(n);
        if (it == named.end() || !it->second.first) return false;
        return v = it->second.second, true;
    };
    for (u32 k = 0; k < m.h(0x104); k++) {
        const u32 at = m.h(0x100) + 8 * k;
        const std::string n = m.text(m.h(at));
        if ((n == "__aeabi_atexit" && find("nnroAeabiAtexit_")) || find(n)) batch(m, m.h(at + 4), v);
    }
    for (u32 k = 0; k < m.h(0xF4); k++) {
        const u32 at = m.h(0xF0) + 20 * k;
        const std::string n = m.text(m.h(at));
        const Cro *from = n == crs.name ? &crs : nullptr;
        if (!from)
            for (const Cro &c : mods)
                if (c.name == n) from = &c;
        if (!from) continue;
        const bool main = from == &crs;  // (its symbols are always there; another module's may be unloaded)
        for (u32 j = 0; j < m.h(at + 8); j++) {
            const u32 x = m.h(at + 4) + 8 * j, index = m.h(x);
            if (index < from->h(0xDC) && from->where(from->h(from->h(0xD8) + 4 * index), v)) batch(m, m.h(x + 4), v, main);
        }
        for (u32 j = 0; j < m.h(at + 16); j++) {
            const u32 x = m.h(at + 12) + 8 * j;
            if (from->where(m.h(x), v)) batch(m, m.h(x + 4), v, main);
        }
    }
}

bool CroSet::link(std::map<std::string, std::vector<u8>> files, std::string &why) {
    for (auto &[path, data] : files) {
        Cro m;
        const bool is_static = path.ends_with(".crs");
        if (!m.read(std::move(data))) return why = path + " isn't a module", false;
        if (is_static) crs = std::move(m), has_static = true;
        else mods.push_back(std::move(m));
    }
    if (!has_static) return mods.clear(), true;
    std::stable_sort(mods.begin(), mods.end(), [](const Cro &a, const Cro &b) { return a.name < b.name; });
    u32 at = CRO_BASE;
    for (Cro &m : mods) {
        m.base = at, at += m.slot_size();
        if (at > 0x20000000) return why = "its modules don't fit", false;
        const u32 data = (m.base + m.d.size() + 0xFFF) & ~0xFFFu, zeros = (data + m.seg_size(2) + 0xFFF) & ~0xFFFu;
        for (const Cro::Seg &s : m.segs) m.seg_addr.push_back(s.type == 2 ? data : s.type == 3 ? zeros : m.base + s.off);
    }
    for (const Cro::Seg &s : crs.segs) crs.seg_addr.push_back(s.off);  // (the static module's are addresses)

    for (const Cro &m : mods)
        for (u32 k = 0, a; k < m.h(0x12C); k++) {
            const u32 r = m.h(0x128) + 12 * k;
            if (r + 12ull > m.d.size()) break;
            const u32 sym = m.d[r + 5];
            if (m.where(m.h(r), a) && sym < m.seg_addr.size()) patch(a, m.d[r + 4], m.seg_addr[sym] + m.h(r + 8), m.segs[sym].type < 2);
        }
    const auto exports = [&](const Cro &m, auto work) {  // (a name given twice: the last one's)
        std::unordered_map<std::string, u32> own;
        for (u32 k = 0; k < m.h(0xD4); k++) own[m.text(m.h(m.h(0xD0) + 8 * k))] = m.h(m.h(0xD0) + 8 * k + 4);
        for (const auto &[n, tag] : own) work(n, tag);
    };
    const auto name_all = [&](const Cro &m) {
        exports(m, [&](const std::string &n, u32 tag) {
            u32 a = 0;
            const bool ok = m.where(tag, a);
            named.emplace(n, std::pair(ok, a));  // (the first module that has it)
        });
    };
    name_all(crs);
    for (const Cro &m : mods) name_all(m);
    for (const Cro &m : mods) imports(m);
    imports(crs);
    named.clear();

    for (const Cro &m : mods) {
        u32 a;
        const auto add = [&](u32 tag) {
            if (tag != ~0u && m.where(tag, a)) entries.push_back(a);
        };
        const auto code = [&](u32 tag) {
            if (tag != ~0u && (tag & 15) < m.segs.size() && !m.segs[tag & 15].type) add(tag);
        };
        for (u32 o : {0xA0, 0xA4, 0xA8, 0xAC}) add(m.h(o));
        exports(m, [&](const std::string &, u32 tag) { code(tag); });
        for (u32 k = 0; k < m.h(0xDC); k++) code(m.h(m.h(0xD8) + 4 * k));
    }
    std::sort(entries.begin(), entries.end());
    entries.erase(std::unique(entries.begin(), entries.end()), entries.end());
    return true;
}

static u32 word_at(const std::vector<u8> &b, u64 o) {
    u32 v = 0;
    if (o + 4 <= b.size()) memcpy(&v, &b[o], 4);
    return v;
}

static bool is_modules(const std::string &name) { return name.ends_with(".cro") || name.ends_with(".crs") || name.ends_with(".cro.p") || name.ends_with("cro.sarc"); }

// the modules in one file of the RomFS: itself, or the ones it packs
static bool take_modules(const std::string &path, std::vector<u8> data, std::map<std::string, std::vector<u8>> &found, std::string &why) {
    const auto inflate = [](const u8 *p, u32 packed, std::vector<u8> &to, u32 size) {
        uLongf n = size;
        to.resize(size);
        return size >= 0x138 && uncompress(to.data(), &n, p, packed) == Z_OK && n == size && !memcmp(&to[0x80], "CRO0", 4);
    };
    if (path.ends_with("cro.sarc")) {
        if (data.size() <= 16 || memcmp(&data[0], "SARC", 4) || memcmp(&data[8], "CRC", 3)) return true;
        // (one file with all of a game's modules: a count, then each one's place and sizes, zlib streams)
        for (u32 k = 0; k < word_at(data, 4); k++) {
            const u64 e = 0x10 + 16ull * k;
            const u32 at = word_at(data, e + 4), size = word_at(data, e + 8), packed = word_at(data, e + 12);
            std::vector<u8> m;
            if ((u64)at + packed > data.size() || size > 64u << 20 || !inflate(&data[at], packed, m, size)) return why = path + " is damaged", false;
            Cro c;
            c.read(m);
            found[path.substr(0, path.size() - 8) + c.name + ".cro"] = std::move(m);
        }
    } else if (path.ends_with(".p")) {
        const u32 size = word_at(data, 8), packed = word_at(data, 12);
        std::vector<u8> m;
        if (data.size() < 16 || memcmp(&data[0], "NDCF", 4) || packed > data.size() - 16 || size > 64u << 20 || !inflate(&data[16], packed, m, size))
            return why = path + " is damaged", false;
        found[path.substr(0, path.size() - 2)] = std::move(m);
    } else {
        found[path] = std::move(data);
    }
    return true;
}

bool replace_modules(const std::vector<std::pair<std::string, std::string>> &with, std::map<std::string, std::vector<u8>> &files, std::string &why) {
    const auto low = [](std::string s) {
        for (char &c : s) c = c >= 'A' && c <= 'Z' ? c + 32 : c;
        return s;
    };
    for (const auto &[path, host] : with) {
        std::vector<u8> d;
        FILE *f = fopen(host.c_str(), "rb");
        if (!f) return why = "no " + host, false;
        static u8 buf[1 << 14];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) d.insert(d.end(), buf, buf + n);
        fclose(f);
        std::map<std::string, std::vector<u8>> found;
        const std::string name = is_modules(path) ? path : low(path);
        if (!take_modules(name, std::move(d), found, why)) return false;
        for (auto &[p, m] : found) {
            auto it = files.find(p);
            for (auto k = files.begin(); it == files.end() && k != files.end(); ++k)
                if (low(k->first) == low(p)) it = k;
            (it == files.end() ? files[p] : it->second) = std::move(m);
        }
    }
    return true;
}

bool read_modules(FILE *f, u64 at, std::map<std::string, std::vector<u8>> &files, std::string &why) {
    const auto read = [&](u64 off, size_t n, std::vector<u8> &to) {
        if (n > 256u << 20) return false;
        to.resize(n);
        return !fseeko(f, (off_t)(at + off), SEEK_SET) && fread(to.data(), 1, n, f) == n;
    };
    const auto word = word_at;
    std::vector<u8> head, dirs, names, data;
    why = "its RomFS can't be read";
    if (!read(0, 0x28, head) || !read(word(head, 0x0C), word(head, 0x10), dirs) || !read(word(head, 0x1C), word(head, 0x20), names)) return false;
    const auto utf8 = [](const std::vector<u8> &b, u64 o, u32 bytes) {
        std::string s;
        for (u32 k = 0; k + 2 <= bytes && o + k + 2 <= b.size(); k += 2) {
            const u32 c = b[o + k] | b[o + k + 1] << 8;
            if (c < 0x80) s += (char)c;
            else s += {(char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 63)), (char)(0x80 | (c & 63))};
        }
        return s;
    };
    std::map<std::string, std::vector<u8>> found;
    std::vector<std::pair<u32, std::string>> todo = {{0, "/"}};
    for (u32 guard = 0; !todo.empty() && guard < 1u << 20; guard++) {
        const auto [dir, prefix] = todo.back();
        todo.pop_back();
        if (dir + 0x18ull > dirs.size()) return false;
        for (u32 x = word(dirs, dir + 12), n = 0; x != ~0u; x = word(names, x + 4ull), n++) {
            if (x + 0x20ull > names.size() || n >= 1u << 20) return false;
            const std::string name = utf8(names, x + 32ull, word(names, x + 28ull));
            if (!is_modules(name)) continue;
            const u64 off = word(names, x + 8ull) | (u64)word(names, x + 12ull) << 32, size = word(names, x + 16ull) | (u64)word(names, x + 20ull) << 32;
            if (!read(word(head, 0x24) + off, size, data)) return false;
            if (!take_modules(prefix + name, std::move(data), found, why)) return false;
        }
        for (u32 x = word(dirs, dir + 8), n = 0; x != ~0u; x = word(dirs, x + 4ull), n++) {
            if (x + 0x18ull > dirs.size() || n >= 1u << 20) return false;
            todo.push_back({x, prefix + utf8(dirs, x + 24ull, word(dirs, x + 20ull)) + "/"});
        }
    }
    for (auto &[path, d] : found) files[path] = std::move(d);
    why.clear();
    return true;
}

}  // namespace translator
#endif
