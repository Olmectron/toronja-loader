#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "home.h"

#include <algorithm>
#include <cstdio>

#include "home_key.h"

namespace direct {
namespace {

const u8 k_main[] = {
#embed "home_main.nso"
};
const u8 k_npdm[] = {
#embed "home_main.npdm"
};
const char k_path[] = "3ds-nx: the path of the NRO", k_args[] = "3ds-nx: its arguments";  // (the places in home_main.nso, 512 and 1024 bytes)

size_t up(size_t n, size_t to) { return (n + to - 1) / to * to; }
void put(Bytes &b, const void *p, size_t n) { b.insert(b.end(), (const u8 *)p, (const u8 *)p + n); }
void put(Bytes &b, const Hash &h) { put(b, h.b, 32); }

Bytes pfs0(const std::vector<std::pair<std::string, const Bytes *>> &files) {
    std::string names;
    for (const auto &f : files) names += f.first + '\0';
    const size_t head = up(0x10 + 0x18 * files.size() + names.size(), 0x20);
    names.resize(head - 0x10 - 0x18 * files.size());
    Bytes b(0x10 + 0x18 * files.size());
    memcpy(&b[0], "PFS0", 4), w32(&b[4], files.size()), w32(&b[8], names.size());
    u64 at = 0, name = 0;
    for (size_t k = 0; k < files.size(); k++) {
        u8 *e = &b[0x10 + 0x18 * k];
        w64(e, at), w64(e + 8, files[k].second->size()), w32(e + 16, name);
        at += files[k].second->size(), name += files[k].first.size() + 1;
    }
    put(b, names.data(), names.size());
    for (const auto &f : files) put(b, f.second->data(), f.second->size());
    return b;
}

// a file system's section: its bytes and its header
struct Section {
    Bytes body, head = Bytes(0x200);
};
Section pfs_section(const Bytes &fs, size_t block) {
    Section s;
    for (size_t at = 0; at < fs.size(); at += block) put(s.body, sha256(&fs[at], std::min(block, fs.size() - at)));
    const size_t hashes = s.body.size(), start = up(hashes, 0x200);
    u8 *h = s.head.data();
    h[0] = 2, h[2] = 1, h[3] = 2, h[4] = 3;
    memcpy(h + 8, sha256(s.body.data(), hashes).b, 32);
    w32(h + 0x28, block), w32(h + 0x2C, 2), w64(h + 0x38, hashes), w64(h + 0x40, start), w64(h + 0x48, fs.size());
    s.body.resize(start);
    put(s.body, fs.data(), fs.size());
    s.body.resize(up(s.body.size(), 0x200));
    return s;
}

Section romfs_section(const std::vector<std::pair<std::string, const Bytes *>> &files) {  // all of them in its root
    Bytes fs(0x200), entries;
    u32 buckets[3] = {~0u, ~0u, ~0u};
    for (size_t k = 0; k < files.size(); k++) {
        const auto &[name, data] = files[k];
        u32 x = 123456789;
        for (u8 c : name) x = (x >> 5 | x << 27) ^ c;
        const u32 at = entries.size();
        fs.resize(up(fs.size(), 16));
        entries.resize(at + 32 + up(name.size(), 4));
        u8 *e = &entries[at];
        w32(e + 4, k + 1 < files.size() ? entries.size() : ~0u), w64(e + 8, fs.size() - 0x200), w64(e + 16, data->size());
        w32(e + 24, buckets[x % 3]), w32(e + 28, name.size());
        buckets[x % 3] = at;
        memcpy(e + 32, name.data(), name.size());
        put(fs, data->data(), data->size());
    }
    fs.resize(up(fs.size(), 4));
    const u32 dirs = fs.size();
    const u32 dir[9] = {0, ~0u, ~0u, 0, ~0u, ~0u, 0, ~0u, 0};  // the hashes (one name, the root's, of hash 123456789), then the root
    static_assert(123456789 % 3 == 0);
    put(fs, dir, sizeof dir), put(fs, buckets, sizeof buckets), put(fs, entries.data(), entries.size());
    const u64 head[10] = {0x50, dirs, 12, dirs + 12, 24, dirs + 36, 12, dirs + 48, entries.size(), 0x200};
    memcpy(&fs[0], head, sizeof head);

    constexpr size_t block = 0x4000;
    Bytes level[6];
    level[5] = fs;
    for (int k = 4; k >= 0; k--) {
        Bytes up_to = level[k + 1];
        up_to.resize(up(up_to.size(), block));
        for (size_t at = 0; at < up_to.size(); at += block) put(level[k], sha256(&up_to[at], block));
        level[k].resize(up(level[k].size(), block));
    }
    Section s;
    u8 *h = s.head.data();
    h[0] = 2, h[3] = 3, h[4] = 3;
    memcpy(h + 8, "IVFC", 4), w32(h + 12, 0x20000), w32(h + 16, 32), w32(h + 20, 7);
    for (int k = 0; k < 6; k++) {
        u8 *l = h + 0x18 + 0x18 * k;
        w64(l, s.body.size()), w64(l + 8, level[k].size()), w32(l + 16, 14);
        put(s.body, level[k].data(), level[k].size());
        s.body.resize(up(s.body.size(), block));
    }
    memcpy(h + 0xC8, sha256(level[0].data(), level[0].size()).b, 32);
    return s;
}

// RSA-2048 with home_key.h's key: SHA-256 and PSS, a salt of 32 bytes
void mul(u32 *r, const u32 *a, const u32 *b, u32 n0) {  // Montgomery's: a * b / 2^2048
    u32 t[66] = {};
    for (int i = 0; i < 64; i++) {
        u64 c = 0;
        for (int j = 0; j < 64; j++) c += (u64)a[i] * b[j] + t[j], t[j] = (u32)c, c >>= 32;
        c += t[64], t[64] = (u32)c, t[65] = (u32)(c >> 32);
        const u32 m = t[0] * n0;
        c = ((u64)m * k_home_n[0] + t[0]) >> 32;
        for (int j = 1; j < 64; j++) c += (u64)m * k_home_n[j] + t[j], t[j - 1] = (u32)c, c >>= 32;
        c += t[64], t[63] = (u32)c, t[64] = t[65] + (u32)(c >> 32);
    }
    s64 c = 0;
    u32 d[64];
    for (int j = 0; j < 64; j++) c += (s64)t[j] - k_home_n[j], d[j] = (u32)c, c >>= 32;
    memcpy(r, t[64] || c >= 0 ? d : t, 256);
}
void sign(const u8 *p, size_t n, u8 *out) {
    const Hash m = sha256(p, n);
    u8 salt[32], em[256] = {};
    memcpy(salt, sha256(m.b, 32).b, 32);  // (any will do: the key is public)
    Sha256 h;
    h.add(em, 8), h.add(m.b, 32), h.add(salt, 32);
    const Hash hash = h.end();
    constexpr size_t db = 256 - 32 - 1;
    em[db - 33] = 1, memcpy(em + db - 32, salt, 32);
    for (u32 k = 0, at = 0; at < db; k++) {
        Sha256 g;
        const u8 count[4] = {0, 0, 0, (u8)k};
        g.add(hash.b, 32), g.add(count, 4);
        const Hash x = g.end();
        for (int i = 0; i < 32 && at < db; i++) em[at++] ^= x.b[i];
    }
    em[0] &= 0x7F, memcpy(em + db, hash.b, 32), em[255] = 0xBC;

    u32 n0 = 1, x[64], r[64], one[64] = {1};
    for (int i = 0; i < 5; i++) n0 *= 2 - k_home_n[0] * n0;
    n0 = -n0;
    for (int i = 0; i < 64; i++) x[i] = (u32)em[252 - 4 * i] << 24 | em[253 - 4 * i] << 16 | em[254 - 4 * i] << 8 | em[255 - 4 * i];
    u32 rr[64] = {1};  // 2^4096 mod n, by doubling
    for (int i = 0; i < 4096; i++) {
        u64 c = 0;
        for (u32 &w : rr) c += (u64)w << 1, w = (u32)c, c >>= 32;
        s64 b = 0;
        u32 d[64];
        for (int j = 0; j < 64; j++) b += (s64)rr[j] - k_home_n[j], d[j] = (u32)b, b >>= 32;
        if (c || b >= 0) memcpy(rr, d, 256);
    }
    mul(x, x, rr, n0), mul(r, one, rr, n0);
    for (int i = 2047; i >= 0; i--) {
        mul(r, r, r, n0);
        if (k_home_d[i / 32] >> i % 32 & 1) mul(r, r, x, n0);
    }
    mul(r, r, one, n0);
    for (int i = 0; i < 64; i++)
        for (int k = 0; k < 4; k++) out[255 - 4 * i - k] = (u8)(r[i] >> 8 * k);
}

Nca content(u8 type, u64 id, Section s, const HomeKeys &keys) {
    Nca c;
    c.type = type;
    Bytes &f = c.file;
    f.resize(0xC00);
    u8 *h = f.data();
    memcpy(h + 0x200, "NCA3", 4), h[0x205] = type == 0 ? 1 : type == 1 ? 0 : 2;
    w64(h + 0x208, 0xC00 + s.body.size()), w64(h + 0x210, id), w32(h + 0x21C, 0x000C1100);
    w32(h + 0x240, 0xC00 / 0x200), w32(h + 0x244, (0xC00 + s.body.size()) / 0x200), h[0x248] = 1;
    memcpy(h + 0x280, sha256(s.head.data(), 0x200).b, 32);
    memcpy(h + 0x400, s.head.data(), 0x200);
    Key body;
    memcpy(body.b, sha256(h + 0x200, 0x200).b, 16);  // (the body's key: any will do)
    for (int k = 0; k < 4; k++) memcpy(h + 0x300 + 16 * k, body.b, 16);
    aes_encrypt(keys.area, h + 0x300, 0x40);
    if (type == 1) sign(h + 0x200, 0x200, h + 0x100);
    aes_ctr(body, Key(), 0xC00, s.body.data(), s.body.size());
    put(f, s.body.data(), s.body.size());
    h = f.data();
    for (int k = 0; k < 6; k++) {  // XTS, each 0x200 bytes a sector, its number written high byte first
        Key t;
        t.b[15] = (u8)k;
        aes_encrypt(keys.header[1], t.b, 16);
        for (u8 *p = h + 0x200 * k; p < h + 0x200 * (k + 1); p += 16) {
            for (int i = 0; i < 16; i++) p[i] ^= t.b[i];
            aes_encrypt(keys.header[0], p, 16);
            for (int i = 0; i < 16; i++) p[i] ^= t.b[i];
            u8 carry = 0;
            for (u8 &b : t.b) {
                const u8 next = b >> 7;
                b = (u8)(b << 1 | carry), carry = next;
            }
            if (carry) t.b[0] ^= 0x87;
        }
    }
    memcpy(c.id, sha256(f.data(), f.size()).b, 16);
    return c;
}

std::string hex(const u8 *p, size_t n) {
    std::string s;
    char b[3];
    for (size_t k = 0; k < n; k++) snprintf(b, sizeof b, "%02x", p[k]), s += b;
    return s;
}

void text(u8 *to, size_t most, std::string s) {  // cut between letters
    while (s.size() >= most) {
        while (!s.empty() && ((u8)s.back() & 0xC0) == 0x80) s.pop_back();
        if (!s.empty()) s.pop_back();
    }
    memcpy(to, s.data(), s.size());
}

}  // namespace

bool HomeKeys::load(const std::string &path) {
    Bytes f;
    if (!read_file(path, f)) return false;
    int found = 0;
    const std::string all(f.begin(), f.end());
    const auto take = [&](const char *name, Key *to, int n) {
        for (size_t s = 0; s < all.size();) {
            const size_t e = std::min(all.find('\n', s), all.size());
            std::string line;
            for (size_t k = s; k < e; k++)
                if (!isspace((u8)all[k])) line += all[k];
            s = e + 1;
            const std::string start = std::string(name) + "=";
            if (line.rfind(start, 0) || line.size() != start.size() + 32 * n) continue;
            for (int k = 0; k < 16 * n; k++) to[k / 16].b[k % 16] = (u8)strtoul(line.substr(start.size() + 2 * k, 2).c_str(), nullptr, 16);
            found++;
            return;
        }
    };
    take("header_key", header, 2), take("key_area_key_application_00", &area, 1);
    return found == 2;
}

u64 home_id(u64 game) { return 0x01FF3D0000000000ull | (game >> 8 & 0xFFFFFF) << 16 | 0xE000; }  // (the PC tool's end in 0000 to C000: both can be there)
u64 home_file_id(const std::string &path) {
    std::string p = path.substr(std::min(path.find('/'), path.size()));
    for (char &c : p) c = (char)tolower((u8)c);  // (the card doesn't tell capitals apart)
    const Hash h = sha256(p.data(), p.size());
    return 0x01FF3E0000000000ull | (u64)h.b[0] << 32 | (u64)h.b[1] << 24 | (u64)h.b[2] << 16 | (h.b[3] & 0xE0) << 8;
}
u64 home_wireless(u64 id) { return id >> 40 == 0x01FF3E ? 0x01FF3E0000000000ull : id; }
bool is_home_id(u64 id) { return id >> 40 == 0x01FF3E || (id >> 40 == 0x01FF3D && (id & 0xFFFF) == 0xE000); }

bool make_package(const Icon &icon, const HomeKeys &keys, Package &out, std::string &why) {
    if (icon.nro.size() >= 512 || icon.args.size() >= 1024) return why = "the NRO's path is too long", false;
    // the program: where it goes and with what
    Bytes main(k_main, k_main + sizeof k_main), npdm(k_npdm, k_npdm + sizeof k_npdm);
    for (const auto &[mark, value, room] : {std::tuple<const char *, const std::string &, size_t>{k_path, icon.nro, 512}, {k_args, icon.args, 1024}}) {
        const auto at = std::search(main.begin(), main.end(), mark, mark + strlen(mark) + 1);
        if (at == main.end()) return why = "this NRO is damaged", false;
        std::fill(at, at + room, 0), std::copy(value.begin(), value.end(), at);
    }
    const u32 aci = r32(&npdm[0x70]), acid = r32(&npdm[0x78]);
    w64(&npdm[aci + 0x10], icon.id), w64(&npdm[acid + 0x210], icon.id), w64(&npdm[acid + 0x218], icon.id);
    out.contents.push_back(content(1, icon.id, pfs_section(pfs0({{"main", &main}, {"main.npdm", &npdm}}), 0x10000), keys));

    // its name, its picture, and what the console asks of any title
    Bytes nacp(0x4000);
    for (int lang = 0; lang < 16; lang++) text(&nacp[0x300 * lang], 0x200, icon.name), text(&nacp[0x300 * lang + 0x200], 0x100, icon.author);
    // (Who plays isn't asked and no room is taken for saves: the games' are on the card. Until 2026-12-26 both were, and an icon didn't
    // open on a console with less than 64 MB free)
    w32(&nacp[0x302C], 0xBFF), nacp[0x3036] = 1;  // (the languages; the warning before closing)
    const u8 ages[16] = {12, 255, 255, 10, 255, 12, 12, 12, 12, 12, 13, 13, 255, 255, 255, 255};
    memcpy(&nacp[0x3040], ages, 16), memset(&nacp[0x3050], 0xFF, 16), memcpy(&nacp[0x3060], "1.0.0", 5);
    w64(&nacp[0x3038], icon.id), w64(&nacp[0x3070], icon.id + 0x1000), w64(&nacp[0x3078], icon.id);
    for (int k = 0; k < 8; k++) w64(&nacp[0x30B0 + 8 * k], icon.wireless);
    nacp[0x30F0] = 2;
    out.contents.push_back(content(3, icon.id, romfs_section({{"control.nacp", &nacp}, {"icon_AmericanEnglish.dat", &icon.picture}}), keys));

    // the record of both
    Bytes &m = out.meta;
    m.assign(0x30, 0);
    w64(&m[0], icon.id), m[12] = 0x80, m[14] = 16, m[16] = (u8)out.contents.size(), w64(&m[0x20], icon.id + 0x800);
    for (const Nca &c : out.contents) {
        put(m, sha256(c.file.data(), c.file.size())), put(m, c.id, 16);
        u8 e[8] = {};
        w32(e, c.file.size()), e[6] = c.type;
        put(m, e, 8);
    }
    m.resize(m.size() + 32);
    out.contents.push_back(content(0, icon.id, pfs_section(pfs0({{"Application_" + hex16(icon.id) + ".cnmt", &m}}), 0x1000), keys));

    std::vector<std::pair<std::string, const Bytes *>> files;
    for (const Nca &c : out.contents) files.push_back({hex(c.id, 16) + (c.type ? ".nca" : ".cnmt.nca"), &c.file});
    out.nsp = pfs0(files);
    return true;
}

}  // namespace direct
#endif
