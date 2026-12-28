#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#define _FILE_OFFSET_BITS 64
#include "dump.h"

#include <strings.h>
#include <sys/stat.h>

#include <algorithm>

namespace direct {
namespace {

constexpr u64 MU = 0x200;

struct FileSource : Source {
    using Source::read;
    std::shared_ptr<File> f;
    u64 base;
    FileSource(std::shared_ptr<File> f, u64 at, u64 n) : f(std::move(f)), base(at) { size = n; }
    bool read(u64 at, void *to, size_t n) override {
        return at + n <= size && !fseeko(f->f, (off_t)(base + at), SEEK_SET) && fread(to, 1, n, f->f) == n;
    }
};

// a CIA's content, in one CBC chain
struct CbcSource : Source {
    SourcePtr in;
    Key key, iv;
    CbcSource(SourcePtr s, const Key &k, const Key &v) : in(std::move(s)), key(k), iv(v) { size = in->size; }
    bool read(u64 at, void *to, size_t n) override {
        const u64 lo = at & ~15ull, hi = (at + n + 15) & ~15ull;
        Key was = iv;
        if (hi > size || (lo && !in->read(lo - 16, was.b, 16))) return false;
        if (lo == at && hi == at + n) {  // (straight where it goes)
            if (!in->read(at, to, n)) return false;
            return aes_cbc_decrypt(key, was, (u8 *)to, n), true;
        }
        Bytes b;
        if (!in->read(lo, b, (size_t)(hi - lo))) return false;
        aes_cbc_decrypt(key, was, b.data(), b.size());
        return memcpy(to, &b[(size_t)(at - lo)], n), true;
    }
};

// an encrypted NCCH: ranges with a key each, one counter for each region
struct NcchSource : Source {
    struct Part {
        u64 lo, hi;
        Key key, ctr;
        u64 from;  // where the counter begins
    };
    SourcePtr in;
    std::vector<Part> parts;
    bool read(u64 at, void *to, size_t n) override {
        return in->read(at, to, n) && (decrypt(at, to, n), true);
    }
    void decrypt(u64 at, void *to, size_t n) const {
        for (const Part &p : parts) {
            const u64 lo = std::max(at, p.lo), hi = std::min(at + n, p.hi);
            if (lo < hi) aes_ctr(p.key, p.ctr, lo - p.from, (u8 *)to + (lo - at), (size_t)(hi - lo));
        }
        if (at < 0x190 && at + n > 0x188) {  // the header says now that it isn't encrypted
            u8 *h = (u8 *)to;
            if (at <= 0x18B && at + n > 0x18B) h[0x18B - at] = 0;
            if (at <= 0x18F && at + n > 0x18F) h[0x18F - at] = (u8)((h[0x18F - at] & ~0x21) | 4);
        }
    }
};

bool hashed(Source &s, u64 at, u64 n, const u8 *want) {
    Bytes b;
    return n && n <= 64u << 20 && s.read(at, b, (size_t)n) && !memcmp(sha256(b.data(), b.size()).b, want, 32);
}

}  // namespace

bool open_ncch(SourcePtr src, const Place &place, const Keys *keys, Ncch &o, std::string &why, bool *needs_keys) {
    if (needs_keys) *needs_keys = false;
    u8 *const h = o.header;
    if (!src->read(0, h, 0x200)) return why = "it is cut short", false;
    if (memcmp(h + 0x100, "NCCH", 4)) return why = "its program is missing or damaged", false;
    const u64 part_id = r64(h + 0x108);
    o.program_id = r64(h + 0x118);
    o.product.assign((const char *)h + 0x150, strnlen((const char *)h + 0x150, 16));
    const u32 ex = r32(h + 0x180);
    o.exefs_at = r32(h + 0x1A0) * MU, o.exefs_size = r32(h + 0x1A4) * MU;
    const u64 rom = r32(h + 0x1B0) * MU, rom_room = r32(h + 0x1B4) * MU;
    if (o.exefs_at + o.exefs_size > src->size || rom + rom_room > src->size) return why = "it is cut short: copy it to the card again", false;
    // whether it is plain, whatever its flags say: the first region with a hash tells
    const bool plain = ex ? hashed(*src, 0x200, 0x400, h + 0x160)
                       : o.exefs_size ? hashed(*src, o.exefs_at, r32(h + 0x1A8) * MU, h + 0x1C0)
                       : rom_room ? hashed(*src, rom, r32(h + 0x1B8) * MU, h + 0x1E0) : true;
    o.encrypted = !plain, o.src = src, o.place = plain ? place : Place{};
    if (!plain) {
        if (h[0x18F] & 4) return why = "it is damaged (it says it isn't encrypted, and its header fails its check)", false;
        auto s = std::make_shared<NcchSource>();
        s->in = src, s->size = src->size;
        const u8 method = h[0x18B], flags = h[0x18F];
        Key y, first, second;
        memcpy(y.b, h, 16);
        const auto lacks = [&](const char *what) {
            if (needs_keys) *needs_keys = true;
            return why = std::string("it is encrypted and the keys folder lacks ") + what, false;
        };
        if (flags & 1) {
            if (o.program_id >> 36 & 1) return why = "it is encrypted for the system's own programs", false;
            // (a key of zeros)
        } else {
            if (!keys || !keys->has_x[0x2C]) return lacks("boot9.bin");
            first = second = Keys::normal(keys->x[0x2C], y);
            const int slot = method == 0 ? 0x2C : method == 1 ? 0x25 : method == 10 ? 0x18 : method == 11 ? 0x1B : 0;
            if (!slot) return why = "it is encrypted in a way this doesn't know", false;
            if (flags & 0x20) {
                const auto it = keys->seeds.find(o.program_id);
                if (it == keys->seeds.end()) return lacks("this game's seed (seeddb.bin)");
                u8 b[32];
                memcpy(b, it->second.b, 16), w64(b + 16, o.program_id);
                if (memcmp(sha256(b, 24).b, h + 0x114, 4)) return lacks("this game's seed: seeddb.bin has another one");
                memcpy(b, y.b, 16), memcpy(b + 16, it->second.b, 16);
                memcpy(y.b, sha256(b, 32).b, 16);
            }
            if (!keys->has_x[slot]) return lacks("GodMode9's own (GodMode9.firm)");
            if (method || flags & 0x20) second = Keys::normal(keys->x[slot], y);
        }
        const u16 version = (u16)(h[0x112] | h[0x113] << 8);
        const auto ctr = [&](int kind, u64 at) {
            Key c;
            if (version == 1) {
                w64(c.b, part_id);
                for (int k = 0; k < 4; k++) c.b[12 + k] = (u8)(at >> (24 - 8 * k));
            } else {
                for (int k = 0; k < 8; k++) c.b[k] = (u8)(part_id >> (56 - 8 * k));
                c.b[8] = (u8)kind;
            }
            return c;
        };
        if (ex) s->parts.push_back({0x200, 0xA00, first, ctr(1, 0x200), 0x200});
        if (o.exefs_size) {
            const Key c = ctr(2, o.exefs_at);
            const u64 end = o.exefs_at + o.exefs_size;
            s->parts.push_back({o.exefs_at, o.exefs_at + 0x200, first, c, o.exefs_at});
            u8 e[0x200];
            if (!s->read(o.exefs_at, e, sizeof e)) return why = "it is cut short", false;
            u64 at = o.exefs_at + 0x200;
            for (int k = 0; k < 10; k++) {  // (in order: each file with its key, what is between them with the first)
                const u8 *f = e + k * 16;
                const u64 lo = o.exefs_at + 0x200 + r32(f + 8), hi = lo + r32(f + 12);
                if (!f[0] || hi == lo) continue;
                if (lo < at || hi > end) return why = "its keys aren't the right ones, or it is damaged", false;
                if (lo > at) s->parts.push_back({at, lo, first, c, o.exefs_at});
                const bool own = !memcmp(f, "icon\0\0\0\0", 8) || !memcmp(f, "banner\0\0", 8);
                s->parts.push_back({lo, hi, own ? first : second, c, o.exefs_at});
                at = hi;
            }
            if (at < end) s->parts.push_back({at, end, first, c, o.exefs_at});
        }
        if (rom_room) s->parts.push_back({rom, rom + rom_room, second, ctr(3, rom), rom});
        o.src = s;
        if ((ex && !hashed(*s, 0x200, 0x400, h + 0x160)) || (o.exefs_size && !hashed(*s, o.exefs_at, r32(h + 0x1A8) * MU, h + 0x1C0)) ||
            (rom_room && !hashed(*s, rom, r32(h + 0x1B8) * MU, h + 0x1E0)))
            return why = "it fails its check: damaged, or encrypted with other keys", false;
    }
    if (rom_room) {
        u8 v[0x60];
        if (!o.src->read(rom, v, sizeof v) || memcmp(v, "IVFC", 4)) return why = "its files' header is damaged", false;
        const u32 shift = r32(v + 0x4C);
        if (shift > 24) return why = "its files' header is damaged", false;
        const u64 block = 1ull << shift, l3 = (0x60 + (u64)r32(v + 8) + block - 1) & ~(block - 1);
        o.romfs_at = rom + l3, o.romfs_size = r64(v + 0x44);
        u8 last;
        if (l3 + o.romfs_size > rom_room || !o.romfs_size || !o.src->read(o.romfs_at + o.romfs_size - 1, &last, 1))
            return why = "it is cut short: copy it to the card again", false;
    }
    return true;
}

void Ncch::decrypt(u64 at, u8 *to, size_t n) const {
    if (const auto s = dynamic_cast<const NcchSource *>(src.get())) s->decrypt(at, to, n);
}

bool Ncch::exheader(Bytes &to, std::string &why) const {
    if (!r32(header + 0x180) || !src->read(0x200, to, 0x800)) return why = "it has no program", false;
    if (memcmp(sha256(to.data(), 0x400).b, header + 0x160, 32)) return why = "its program's header fails its check", false;
    return true;
}

bool Ncch::exefs(const char *name, Bytes &to, std::string &why) const {
    to.clear();
    u8 e[0x200], n[8] = {};
    if (!exefs_size) return true;
    if (!src->read(exefs_at, e, sizeof e)) return why = "it can't be read", false;
    memcpy(n, name, strnlen(name, 8));
    for (int k = 0; k < 10; k++) {
        if (memcmp(e + k * 16, n, 8)) continue;
        const u64 at = r32(e + k * 16 + 8), size = r32(e + k * 16 + 12);
        if (0x200 + at + size > exefs_size || size > 64u << 20) return why = "its program's header is damaged", false;
        if (!src->read(exefs_at + 0x200 + at, to, (size_t)size)) return why = "it can't be read", false;
        if (memcmp(sha256(to.data(), to.size()).b, e + 0x200 - 32 * (k + 1), 32)) return why = std::string(name) + " fails its check: the file is damaged", false;
        return true;
    }
    return true;
}

// Whether its code is a Game Boy Advance's cartridge: what that console looks at before it starts one
static bool gba_code(const Ncch &n) {
    u8 e[0xA0], b[0xC0], sum = 0x19;
    if (!n.exefs_size || !n.src->read(n.exefs_at, e, sizeof e)) return false;
    for (int k = 0; k < 10; k++) {
        if (memcmp(e + k * 16, ".code\0\0\0", 8)) continue;
        if (!n.src->read(n.exefs_at + 0x200 + r32(e + k * 16 + 8), b, sizeof b)) return false;
        for (int i = 0xA0; i < 0xBE; i++) sum = (u8)(sum + b[i]);
        return b[3] == 0xEA && b[0xB2] == 0x96 && !sum;
    }
    return false;
}

u32 crc16(const u8 *p, size_t n) {
    u32 c = 0xFFFF;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xA001 : 0);
    }
    return c;
}

bool Dump::open(const std::string &p, const Keys *keys, std::string &why) {
    *this = {};
    path = p;
    auto f = std::make_shared<File>(p);
    struct stat st;
    if (!f->f || stat(p.c_str(), &st)) return why = "it can't be opened", false;
    const u64 whole = (u64)st.st_size;
    FileSource all(f, 0, whole);
    u8 h[0x200];
    if (!all.read(0, h, sizeof h)) return why = "it isn't a 3DS file", false;
    if (r32(h) == 0x2020) {
        cia = true;
        u8 map[0x2000];
        const auto al = [](u64 v) { return (v + 63) & ~63ull; };
        const u64 tik = al(0x2020) + al(r32(h + 8)), tmd = tik + al(r32(h + 12));
        ticket_size = r32(h + 12);
        const u32 tmd_size = r32(h + 16);
        Bytes t, m;
        if (!all.read(0x20, map, sizeof map) || ticket_size > 1 << 20 || tmd_size > 4 << 20 || !all.read(tik, t, ticket_size) || !all.read(tmd, m, tmd_size))
            return why = "it is cut short", false;
        const auto body = [](const Bytes &b) -> u32 {
            static const u32 k_sizes[6] = {0x240, 0x140, 0x80, 0x240, 0x140, 0x80};
            const u32 k = b.size() > 4 ? b32(b.data()) - 0x10000 : 9;
            return k < 6 ? k_sizes[k] : 0;
        };
        const u32 tb = body(t), mb = body(m);
        if (!tb || !mb || tb + 0x164 > t.size() || mb + 0xC4 + 64 * 36 > m.size()) return why = "its ticket or contents list is damaged", false;
        ticket_id = b64(&t[tb + 0x90]), ticket_version = b16(&t[tb + 0xA6]), key_at = tik + tb + 0x7F, key_index = t[tb + 0xB1];
        const u8 *const q = &m[mb];
        title_id = b64(q + 0x4C), title_type = b32(q + 0x54), version = b16(q + 0x9C);
        u64 at = tmd + al(tmd_size);
        const u32 n = b16(q + 0x9E);
        if (mb + 0xC4 + 64 * 36 + 0x30ull * n > m.size()) return why = "its contents list is damaged", false;
        for (u32 k = 0; k < n; k++) {
            const u8 *c = q + 0xC4 + 64 * 36 + 0x30 * k;
            Content x;
            x.id = b32(c), x.index = b16(c + 4), x.type = b16(c + 6), x.size = b64(c + 8), memcpy(x.hash, c + 16, 32);
            x.present = map[x.index >> 3] & 0x80 >> (x.index & 7);
            if (x.present) {
                x.at = at, at += al(x.size), size += x.size;
                if (x.at + x.size > whole) return why = "it is cut short: copy it to the card again", false;
            }
            contents.push_back(x);
        }
        if (!size) return why = "it holds no contents", false;
    } else {
        for (int k = 0; k < 8; k++) partitions.push_back(0), partitions.push_back(0);
        if (!memcmp(h + 0x100, "NCSD", 4)) {
            for (int k = 0; k < 8; k++) partitions[k * 2] = r32(h + 0x120 + 8 * k) * MU, partitions[k * 2 + 1] = r32(h + 0x124 + 8 * k) * MU;
            if (partitions[0] + partitions[1] > whole) {  // (trimmed ones keep the program whole)
                partitions[1] = whole > partitions[0] ? whole - partitions[0] : 0;
            }
        } else if (!memcmp(h + 0x100, "NCCH", 4)) {
            partitions[1] = whole;
        } else {
            return why = "it isn't a .3ds, .cci, .cxi or .cia file", false;
        }
        size = partitions[1];
        u8 c[0x200];
        if (!all.read(partitions[0], c, sizeof c) || memcmp(c + 0x100, "NCCH", 4)) return why = "its program is missing", false;
        title_id = r64(c + 0x118);
    }
    switch (title_id >> 32) {
    case 0x00040000: kind = Kind::game; break;
    case 0x00040002: kind = Kind::demo; break;
    case 0x0004000E: kind = Kind::update; break;
    case 0x0004008C: kind = Kind::dlc; break;
    case 0x00048004: kind = Kind::game, inside = Inside::dsi; break;
    default: kind = Kind::other;
    }
    if (inside == Inside::dsi) {
        const SourcePtr s = cia ? raw(first_content(), keys, why) : nullptr;
        encrypted = true;  // (never played from its .cia)
        u8 b[0x170];
        if (!s) return needs_keys = cia, false;
        if (!s->read(0, b, sizeof b) || crc16(b, 0x15E) != (b[0x15E] | b[0x15F] << 8)) return why = "it fails its check: damaged, or encrypted with other keys", false;
        return true;
    }
    Ncch n;
    if (!program(keys, n, why)) {
        encrypted = needs_keys;
        return false;
    }
    encrypted = n.encrypted || !n.place;
    if (kind == Kind::game && !n.product.rfind("CTR-N-", 0) && gba_code(n)) inside = Inside::gba;
    return true;
}

SourcePtr Dump::raw(size_t n, const Keys *keys, std::string &why) const {
    auto f = std::make_shared<File>(path);
    if (!f->f) return why = "it can't be opened", nullptr;
    if (!cia) return std::make_shared<FileSource>(f, partitions[n * 2], partitions[n * 2 + 1]);
    const Content &c = contents[n];
    auto s = std::make_shared<FileSource>(f, c.at, c.size);
    if (!(c.type & 1)) return s;
    u8 h[4];
    // (one whose layer was taken off by a tool that left the flag on)
    if (s->read(0x100, h, 4) && !memcmp(h, "NCCH", 4)) return s;
    if (!keys || !keys->has_x[0x3D]) return why = "it is encrypted and the keys folder lacks boot9.bin", nullptr;
    if (key_index > 5 || !keys->has_common[key_index]) return why = "it is encrypted and the keys folder lacks GodMode9's own (GodMode9.firm)", nullptr;
    Key k, iv;
    FileSource all(f, 0, key_at + 16);
    if (!all.read(key_at, k.b, 16)) return why = "it can't be read", nullptr;
    for (int i = 0; i < 8; i++) iv.b[i] = (u8)(title_id >> (56 - 8 * i));
    aes_cbc_decrypt(Keys::normal(keys->x[0x3D], keys->common_y[key_index]), iv, k.b, 16);
    iv = {};
    iv.b[0] = (u8)(c.index >> 8), iv.b[1] = (u8)c.index;
    return std::make_shared<CbcSource>(s, k, iv);
}

bool Dump::content(size_t n, const Keys *keys, Ncch &o, std::string &why) const {
    const SourcePtr s = raw(n, keys, why);
    bool needs = false;
    const bool plain = s && dynamic_cast<FileSource *>(s.get());
    const u64 at = cia ? contents[n].at : partitions[n * 2];
    const bool ok = s && open_ncch(s, plain ? Place{path, at, s->size} : Place{}, keys, o, why, &needs);
    const_cast<Dump *>(this)->needs_keys = !s || needs;
    if (ok && !plain) o.encrypted = true;
    return ok;
}

size_t Dump::first_content() const {
    size_t n = 0;
    while (cia && n < contents.size() && !contents[n].present) n++;
    return n;
}
bool Dump::program(const Keys *keys, Ncch &o, std::string &why) const { return content(first_content(), keys, o, why); }

bool unpack_code(const Bytes &in, Bytes &out) {  // LZ77 from the end backwards. False if it runs out of its bounds
    if (in.size() < 8) return false;
    const u32 ends = r32(&in[in.size() - 8]), grows = r32(&in[in.size() - 4]);
    const size_t tail = ends >> 24, packed = ends & 0xFFFFFF;
    if (tail > packed || packed > in.size() || grows > (64u << 20)) return false;
    out.assign(in.size() + grows, 0);
    memcpy(out.data(), in.data(), in.size());
    size_t i = in.size() - tail, o = out.size();
    const size_t stop = in.size() - packed;
    while (i > stop) {
        u32 bits = out[--i];
        for (int k = 0; k < 8 && i > stop && o; k++, bits <<= 1) {
            if (!(bits & 0x80)) {
                out[--o] = out[--i];
                continue;
            }
            if (i < stop + 2) return false;
            i -= 2;
            const u32 v = out[i] | out[i + 1] << 8;
            const size_t n = (v >> 12) + 3, back = (v & 0xFFF) + 3;
            if (n > o || o - 1 + back >= out.size()) return false;
            for (size_t j = 0; j < n; j++) o--, out[o] = out[o + back];
        }
    }
    return true;
}

std::string smdh_name(const Bytes &d) {
    if (d.size() < 0x2040 || memcmp(d.data(), "SMDH", 4)) return "";
    for (int lang : {1, 0}) {
        std::string s;
        for (u32 o = 8 + lang * 0x200, end = o + 0x80; o < end; o += 2) {
            const u32 c = d[o] | d[o + 1] << 8;
            if (!c) break;
            if (c < 0x80) s += (char)(c < 0x20 ? ' ' : c);
            else if (c < 0x800) s += {(char)(0xC0 | c >> 6), (char)(0x80 | (c & 0x3F))};
            else s += {(char)(0xE0 | c >> 12), (char)(0x80 | (c >> 6 & 0x3F)), (char)(0x80 | (c & 0x3F))};
        }
        if (!s.empty()) return s;
    }
    return "";
}

bool write_file(const std::string &path, const void *d, size_t n) {
    const std::string part = path + ".part";
    bool ok;
    {
        File f(part, "wb");
        ok = f.f && fwrite(d, 1, n, f.f) == n && !fflush(f.f);
    }
    if (ok) remove(path.c_str()), ok = !rename(part.c_str(), path.c_str());
    if (!ok) remove(part.c_str());
    return ok;
}

bool read_file(const std::string &path, Bytes &to) {
    File f(path);
    to.clear();
    if (!f.f) return false;
    fseeko(f.f, 0, SEEK_END);
    const off_t n = ftello(f.f);
    if (n < 0) return false;
    to.resize((size_t)n);
    rewind(f.f);
    return fread(to.data(), 1, to.size(), f.f) == to.size();
}

bool exists(const std::string &path) {
    struct stat st;
    return !stat(path.c_str(), &st);
}

bool make_dirs(const std::string &path) {
    for (size_t at = path.find('/', path.find(':') == std::string::npos ? 1 : path.find(':') + 2);; at = path.find('/', at + 1)) {
#ifdef _WIN32
        mkdir(path.substr(0, at).c_str());
#else
        mkdir(path.substr(0, at).c_str(), 0777);
#endif
        if (at == std::string::npos) break;
    }
    return exists(path);
}

std::string hex16(u64 v) {
    char b[17];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)v);
    return b;
}

bool ends_with(const std::string &s, const char *end) {
    const size_t n = strlen(end);
    return s.size() >= n && !strcasecmp(s.c_str() + s.size() - n, end);
}

}  // namespace direct
#endif
