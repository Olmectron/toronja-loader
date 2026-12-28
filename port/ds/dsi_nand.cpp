// A DSi's internal memory, a made-up one: two FAT drives that hold what a game of the shop finds there (itself, its saves, the console's
// settings) and nothing of Nintendo's. Nothing of it is written out but the saves: its sectors are made as they are read. And the SD
// controller the game reads it through.
#include "dsi.h"

#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <unordered_map>

namespace ds {

static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void put16(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, v), put16(p + 2, v >> 16); }
static void put32b(u8 *p, u32 v) { p[0] = (u8)(v >> 24), p[1] = (u8)(v >> 16), p[2] = (u8)(v >> 8), p[3] = (u8)v; }

// (a chip's numbers as the controller gives them, the lowest byte first)
const u8 k_disk_id[2][16] = {{0x6d, 0x21, 0x43, 0x65, 0x12, 0x03, 0x4d, 0x30, 0x30, 0x46, 0x50, 0x41, 0x00, 0x00, 0x15, 0x00},
                             {0x40, 0x40, 0x96, 0xe9, 0x7f, 0xdb, 0xf6, 0xdf, 0x01, 0x59, 0x0f, 0x2a, 0x01, 0x26, 0x90, 0x00}};

struct Disk {
    enum { MEMORY, ROM, SAVE, PRIV, FONT };
    static constexpr u32 k_cluster = 0x20;  // sectors
    struct Part {
        u32 start, size, fat;  // sectors
        bool wide;             // 16 bits a cluster in its table, or 12
        std::vector<u32> table;
        u32 data() const { return start + 1 + 2 * fat + 0x20; }
        u32 at(u32 cluster) const { return data() + (cluster - 2) * k_cluster; }
    } part[2] = {{0x877, 0x66f89, 0x34, true, {}}, {0x6784d, 0x105b3, 0x09, false, {}}};
    struct Piece {  // sectors one after another
        u32 from, n;
        int what;
        u32 off;  // into the image, the save or `memory`
        u32 size;
    };
    std::vector<Piece> pieces;  // (in the disk's order)
    std::vector<u8> memory;
    std::unordered_map<u32, std::vector<u8>> written;  // what the game wrote but in its saves
    struct Name { std::string path; u32 from, n; };
    std::vector<Name> names;  // (for the log)
    bool font_read = false;

    struct Dir {
        std::string path;
        int part;
        u32 cluster;  // 0: the drive's first
        std::vector<u8> list;
        u32 up;
    };
    std::vector<Dir> dirs;

    u32 take(int p, u32 clusters) {
        std::vector<u32> &t = part[p].table;
        const u32 first = (u32)t.size();
        for (u32 i = 0; i < clusters; i++) t.push_back(i + 1 < clusters ? first + i + 1 : 0xffffff);
        return first;
    }
    static void entry(std::vector<u8> &list, const std::string &name, bool dir, u32 cluster, u32 size) {
        u8 e[32] = {};
        memset(e, ' ', 11);
        if (name[0] == '.') memcpy(e, name.data(), name.size());
        else {
            const size_t dot = name.find('.'), base = std::min(name.size(), dot);
            for (size_t i = 0; i < std::min<size_t>(base, 8); i++) e[i] = (u8)toupper(name[i]);
            if (base > 8) e[6] = '~', e[7] = '1';
            for (size_t i = 0; dot != std::string::npos && dot + 1 + i < name.size(); i++) e[8 + i] = (u8)toupper(name[dot + 1 + i]);
        }
        if (name.find('.') != std::string::npos && name.find('.') > 8 && name[0] != '.') {  // the long name goes before, its end first
            u8 sum = 0;
            for (int i = 0; i < 11; i++) sum = (u8)((sum >> 1 | sum << 7) + e[i]);
            const int parts = (int)(name.size() + 12) / 13;
            for (int part = parts; part; part--) {
                static const u8 k_at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
                u8 l[32] = {};
                l[0] = (u8)(part | (part == parts ? 0x40 : 0)), l[11] = 0x0f, l[13] = sum;
                for (int i = 0; i < 13; i++) {
                    const size_t c = (part - 1) * 13 + i;
                    put16(l + k_at[i], c < name.size() ? (u8)name[c] : c == name.size() ? 0 : 0xffff);
                }
                list.insert(list.end(), l, l + 32);
            }
        }
        e[11] = dir ? 0x10 : 0x20;
        put16(e + 14, 0x6000), put16(e + 16, 0x3c21), put16(e + 18, 0x3c21), put16(e + 22, 0x6000), put16(e + 24, 0x3c21);
        put16(e + 26, cluster), put32(e + 28, size);
        list.insert(list.end(), e, e + 32);
    }
    Dir &folder(int p, const std::string &path) {
        for (Dir &d : dirs)
            if (d.part == p && d.path == path) return d;
        if (path.empty()) return dirs.push_back({"", p, 0, {}, 0}), dirs.back();
        const size_t cut = path.rfind('/');
        const std::string up = cut == std::string::npos ? "" : path.substr(0, cut), name = cut == std::string::npos ? path : path.substr(cut + 1);
        const u32 above = folder(p, up).cluster, mine = take(p, 1);
        entry(folder(p, up).list, name, true, mine, 0);
        dirs.push_back({path, p, mine, {}, above});
        entry(dirs.back().list, ".", true, mine, 0);
        entry(dirs.back().list, "..", true, above, 0);
        return dirs.back();
    }
    void file(int p, const std::string &path, int what, u32 off, u32 size) {
        const size_t cut = path.rfind('/');
        const u32 n = (size + k_cluster * 512 - 1) / (k_cluster * 512), first = n ? take(p, n) : 0;
        entry(folder(p, path.substr(0, cut)).list, path.substr(cut + 1), false, first, size);
        if (!n) return;
        pieces.push_back({part[p].at(first), (size + 511) / 512, what, off, size});
        names.push_back({path, part[p].at(first), n * k_cluster});
    }
    void file(int p, const std::string &path, const std::vector<u8> &b) {
        const u32 off = (u32)memory.size();
        memory.insert(memory.end(), b.begin(), b.end());
        memory.resize((memory.size() + 511) & ~(size_t)511);
        file(p, path, MEMORY, off, (u32)b.size());
    }
    void close() {  // the folders' own sectors
        for (const Dir &d : dirs) {
            const u32 off = (u32)memory.size(), n = d.cluster ? k_cluster : 0x20;
            const u32 from = d.cluster ? part[d.part].at(d.cluster) : part[d.part].start + 1 + 2 * part[d.part].fat;
            memory.insert(memory.end(), d.list.begin(), d.list.end());
            memory.resize(off + n * 512);
            pieces.push_back({from, n, MEMORY, off, n * 512});
            names.push_back({"the folder /" + d.path, from, n});
        }
        std::sort(pieces.begin(), pieces.end(), [](const Piece &a, const Piece &b) { return a.from < b.from; });
    }
    const Piece *piece(u32 s) const {
        auto it = std::upper_bound(pieces.begin(), pieces.end(), s, [](u32 v, const Piece &p) { return v < p.from; });
        if (it == pieces.begin()) return nullptr;
        --it;
        return s < it->from + it->n ? &*it : nullptr;
    }
};

// a drive's first sector
static void boot_sector(u8 *b, u32 cluster, u32 roots, u32 size, u32 fat, u32 hidden, u8 number) {
    b[0] = 0xe9;
    memcpy(b + 3, "TWL     ", 8);
    put16(b + 0x0b, 512), b[0x0d] = (u8)cluster, put16(b + 0x0e, 1), b[0x10] = 2, put16(b + 0x11, roots);
    if (size < 0x10000) put16(b + 0x13, size);
    b[0x15] = 0xf8, put16(b + 0x16, fat), put16(b + 0x18, 0x20), put16(b + 0x1a, 0x10), put32(b + 0x1c, hidden);
    if (size >= 0x10000) put32(b + 0x20, size);
    b[0x24] = number, b[0x26] = 0x29, put32(b + 0x27, 0x12345678), memset(b + 0x2b, ' ', 11);
    b[0x1fe] = 0x55, b[0x1ff] = 0xaa;
}

static void disk_read(Ds &d, u32 s, u8 *b) {
    Disk &k = *d.dsi->disk;
    memset(b, 0, 512);
    if (!k.written.empty())
        if (auto it = k.written.find(s); it != k.written.end()) return (void)memcpy(b, it->second.data(), 512);
    if (!s) {  // the drives' places
        static const u8 k_mbr[3][16] = {{0x00, 0x03, 0x18, 0x04, 0x06, 0x0f, 0xe0, 0x3b, 0x77, 0x08, 0, 0, 0x89, 0x6f, 0x06, 0},
                                        {0x00, 0x02, 0xce, 0x3c, 0x06, 0x0f, 0xe0, 0xbe, 0x4d, 0x78, 0x06, 0, 0xb3, 0x05, 0x01, 0},
                                        {0x00, 0x02, 0xde, 0xbf, 0x01, 0x0f, 0xe0, 0xbf, 0x5d, 0x7e, 0x07, 0, 0xa3, 0x01, 0, 0}};
        memcpy(b + 0x1be, k_mbr, sizeof k_mbr);
        b[0x1fe] = 0x55, b[0x1ff] = 0xaa;
        return;
    }
    if (const Disk::Piece *p = k.piece(s)) {
        const u32 at = p->off + (s - p->from) * 512, n = std::min(512u, p->size - (s - p->from) * 512);
        if (p->what == Disk::ROM) return d.rom.read(at, b, n);
        if (p->what == Disk::FONT && !k.font_read) {
            k.font_read = true;
            log("[dsi] this game writes with the console's own font, which is Nintendo's and isn't here: an open one takes its place\n");
        }
        const std::vector<u8> &v = p->what == Disk::FONT ? dsi_font() : p->what == Disk::SAVE ? d.save : p->what == Disk::PRIV ? d.dsi->priv : k.memory;
        if (at + n <= v.size()) memcpy(b, v.data() + at, n);
        return;
    }
    for (int i = 0; i < 2; i++) {
        const Disk::Part &p = k.part[i];
        if (s == p.start) return boot_sector(b, Disk::k_cluster, 0x200, p.size, p.fat, p.start, (u8)i);
        if (s <= p.start || s >= p.start + 1 + 2 * p.fat) continue;
        const u32 at = (s - p.start - 1) % p.fat * 512;  // (the table, twice)
        if (p.wide) {
            for (u32 j = 0; j < 256; j++)
                if (at / 2 + j < p.table.size()) put16(b + j * 2, p.table[at / 2 + j]);
        } else {
            for (u32 j = 0; j < 512; j++) {
                const u32 o = at + j, c = o / 3 * 2, lo = c < p.table.size() ? p.table[c] & 0xfff : 0, hi = c + 1 < p.table.size() ? p.table[c + 1] & 0xfff : 0;
                b[j] = (u8)((lo | hi << 12) >> (o % 3 * 8));
            }
        }
        return;
    }
}

static void disk_write(Ds &d, u32 s, const u8 *b) {
    Disk &k = *d.dsi->disk;
    const Disk::Piece *p = k.piece(s);
    if (p && (p->what == Disk::SAVE || p->what == Disk::PRIV)) {
        std::vector<u8> &v = p->what == Disk::SAVE ? d.save : d.dsi->priv;
        const u32 at = (s - p->from) * 512, n = std::min(512u, p->size - at);
        if (!memcmp(v.data() + at, b, n)) return;
        memcpy(v.data() + at, b, n);
        d.save_dirty = true;
        if (p->what == Disk::PRIV) d.dsi->priv_dirty = true;
        return;
    }
    if (k.written.size() < 0x8000) k.written[s].assign(b, b + 512);
}

static void disk_log(Ds &d, const char *what, u32 s, u32 n) {
    if (d.log_level < 2) return;
    const Disk &k = *d.dsi->disk;
    for (const Disk::Name &f : k.names)
        if (s >= f.from && s < f.from + f.n) return log("[nand] %s %s +%x (%x sectors)\n", what, f.path.c_str(), (s - f.from) * 512, n);
    log("[nand] %s sector %x (%x sectors)\n", what, s, n);
}

// ---------------------------------------------------------------- what is in it
// A save as the shop leaves it for a new game: a small FAT drive with nothing in it
static void format_save(std::vector<u8> &v, u32 size) {
    v.assign(size, 0);
    if (size < 0x2000) return;
    const u32 all = size / 512;
    // (the parameters the console's own library works out for each size: whole tracks, small clusters)
    const u32 cluster = all > 0x2000 ? 8 : all > 0x800 ? 4 : 1, roots = all < 0x100 ? 0x20 : 0x200;
    u32 fat = 1;
    while ((all - 1 - 2 * fat - roots / 16) / cluster + 2 > fat * 512 * 2 / 3) fat++;
    boot_sector(v.data(), cluster, roots, all, fat, 0, 5);
    for (u32 i = 0; i < 2; i++) v[512 * (1 + i * fat)] = 0xf8, v[512 * (1 + i * fat) + 1] = 0xff, v[512 * (1 + i * fat) + 2] = 0xff;
}

static bool read_file(const std::string &path, std::vector<u8> &v, u32 size) {
    FILE *f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
    if (!f) f = path.empty() ? nullptr : fopen((path + ".old").c_str(), "rb");  // (stopped between the two renames)
    if (!f) return false;
    v.assign(size, 0);
    const size_t n = fread(v.data(), 1, size, f);
    fclose(f);
    if (n != size) log("[save] the file has %zx bytes and the game's save %x\n", n, size);
    return n == size;
}

static std::string priv_path(const Ds &d) { return d.save_path.empty() ? "" : d.save_path + ".private"; }

void dsi_saves_open(Ds &d) {
    const u8 *h = d.dsi->header;
    const u32 pub = le32(h + 0x238), prv = le32(h + 0x23c);
    d.save_opened = true, d.save_dirty = false, d.save_kind = 0;
    d.save.clear();
    if (pub && pub <= 0x2000000 && !read_file(d.save_path, d.save, pub)) format_save(d.save, pub);
    if (prv && prv <= 0x2000000 && !read_file(priv_path(d), d.dsi->priv, prv)) format_save(d.dsi->priv, prv);
}

void dsi_saves_flush(Ds &d) {  // (public.sav goes as a DS's save does: cart.cpp)
    Dsi &s = *d.dsi;
    if (d.save.empty()) d.save_dirty = false;  // (it has only the private one)
    if (!s.priv_dirty || d.save_path.empty()) return;
    const std::string to = priv_path(d), part = to + ".new", old = to + ".old";
    FILE *f = fopen(part.c_str(), "wb");
    if (!f) return;
    const bool whole = fwrite(s.priv.data(), 1, s.priv.size(), f) == s.priv.size();
    if (fclose(f) || !whole) return;
    remove(old.c_str()), rename(to.c_str(), old.c_str());
    if (!rename(part.c_str(), to.c_str())) remove(old.c_str()), s.priv_dirty = false;
}

static std::string title_path(const u8 *h, bool dir) {
    char s[64];
    snprintf(s, sizeof s, "title/%08x/%08x%s", le32(h + 0x234), le32(h + 0x230), dir ? "" : "/content");
    return s;
}

void disk_make(Ds &d) {
    Dsi &s = *d.dsi;
    const u8 *h = s.header;
    dsi_saves_open(d);
    s.disk = std::make_shared<Disk>();
    Disk &k = *s.disk;
    for (Disk::Part &p : k.part) p.table = {0xfffff8, 0xffffff};
    for (int i = 0; i < 2; i++) k.folder(i, "");
    const std::string title = title_path(h, true);
    // the game's own card, so to say: who it is, how large its saves are and its one content
    std::vector<u8> tmd(0x208, 0);
    put32b(&tmd[0], 0x10001);
    put32b(&tmd[0x18c], le32(h + 0x234)), put32b(&tmd[0x190], le32(h + 0x230));
    put32b(&tmd[0x194], 1), tmd[0x198] = h[0x10], tmd[0x199] = h[0x11];
    memcpy(&tmd[0x19a], h + 0x238, 8);
    tmd[0x1dc] = h[0x1e], tmd[0x1df] = 1;
    tmd[0x1eb] = 1, put32b(&tmd[0x1f0], (u32)d.rom.size());
    k.file(0, title + "/content/title.tmd", tmd);
    k.file(0, title + "/content/00000000.app", Disk::ROM, 0, (u32)d.rom.size());
    k.folder(0, title + "/data");
    if (!d.save.empty()) k.file(0, title + "/data/public.sav", Disk::SAVE, 0, (u32)d.save.size());
    if (!s.priv.empty()) k.file(0, title + "/data/private.sav", Disk::PRIV, 0, (u32)s.priv.size());
    for (const char *p : {"import", "shared1", "shared2", "sys", "ticket", "tmp"}) k.folder(0, p);
    k.file(0, "sys/TWLFontTable.dat", Disk::FONT, 0, k_dsi_font);
    // the console's settings, twice
    std::vector<u8> cfg(0x4000, 0xff);
    std::fill(cfg.begin(), cfg.begin() + 0x1b0, 0);
    cfg[0x80] = 1, put16(&cfg[0x84], 0x128);
    memcpy(&cfg[0x88], d.main_ram + 0x400, 0x128);
    Sha1::whole(&cfg[0x88], 0x128, &cfg[0]);
    k.file(0, "shared1/TWLCFG0.dat", cfg);
    k.file(0, "shared1/TWLCFG1.dat", cfg);
    k.folder(1, "photo");
    k.close();
}

void disk_devices(Ds &d, u8 *to) {
    const u8 *h = d.dsi->header;
    memset(to, 0, 0x400);
    const u32 may = le32(h + 0x1b4);
    const std::string title = "nand:/" + title_path(h, true);
    int n = 0;
    auto add = [&](u8 flags, u8 access, const char *name, const std::string &path) {
        u8 *e = to + 0x54 * n;
        e[0] = (u8)('A' + n), e[1] = flags, e[2] = access;
        strncpy((char *)e + 4, name, 15), strncpy((char *)e + 0x14, path.c_str(), 0x3f);
        n++;
    };
    if (may & 8) add(0, 6, "sdmc", "/");
    if (may & 0x10) {
        add(0x81, 0, "nand", "/"), add(0xa1, 0, "nand2", "/");
        add(0x11, 4, "content", title + "/content");
        add(0x11, 4, "shared1", "nand:/shared1"), add(0x11, 6, "shared2", "nand:/shared2"), add(0x31, 6, "photo", "nand2:/photo");
        if (le32(h + 0x23c)) add(0x09, 6, "dataPrv", title + "/data/private.sav");
        if (le32(h + 0x238)) add(0x09, 6, "dataPub", title + "/data/public.sav");
    }
    strncpy((char *)to + 0x3c0, (title + "/content/00000000.app").c_str(), 0x3f);
}

// ---------------------------------------------------------------- the SD controller
enum : u32 { S_ANSWER = 1, S_END = 4, S_LATE = 1u << 22, S_READY = 1u << 24, S_WANTS = 1u << 25 };
static bool wide32(const Sd &s) { return (s.reg[0xd8 / 2] & 2) && (s.irq32 & 2); }
static void sd_irq(Ds &d, int n) {  // the ARM7 told when something it asked to be told of comes
    Sd &s = d.dsi->sd[n];
    const bool full = s.doing == 1 && s.have, wants = s.doing == 2 && s.have;
    const bool on = (s.status & ~s.mask & 0x837f031d) || (wide32(s) && ((full && (s.irq32 & 0x800)) || (wants && (s.irq32 & 0x1000))));
    if (on && !s.irq_was) raise_irq2(d, n ? 10 : 8);
    s.irq_was = on;
}
static void sd_say(Ds &d, int n, u32 bits) {
    Sd &s = d.dsi->sd[n];
    if (bits & ~s.status & ~s.mask) s.irq_was = false;  // (each one anew)
    s.status |= bits;
    sd_irq(d, n);
}
static void sd_soon(Ds &d, u64 &at, u32 cycles) { dsi_soon(d, at = d.sys_cycles + cycles); }
constexpr u32 k_answer = 300, k_block = 500;  // (system cycles: a little faster than the chip)

void sd_ready(Ds &d) {  // the DMAs that wait for the controller
    Sd &s = d.dsi->sd[0];
    while (s.doing && s.have && ndma_start(d.c7, 8)) {}
}
// 512 bytes to be read, or wanted
static void sd_block(Ds &d, int n) {
    Sd &s = d.dsi->sd[n];
    if (s.doing == 1) s.at = 0;
    s.have = 512;
    if (s.doing == 1) {
        if (s.data) memcpy(s.buf, s.data, 512);
        else disk_read(d, s.lba++, s.buf);
    }
    s.irq_was = false;
    if (!wide32(s)) sd_say(d, n, s.doing == 1 ? S_READY : S_WANTS);
    else sd_irq(d, n), n ? void() : sd_ready(d);
}
static void sd_moved(Ds &d, int n) {  // the block is gone
    Sd &s = d.dsi->sd[n];
    s.have = s.at = 0;
    if (s.doing == 2) disk_write(d, s.lba++, s.buf);
    s.irq_was = false;
    if (--s.blocks) return sd_soon(d, s.block_at, k_block);
    s.ending = true;
    sd_soon(d, s.block_at, k_answer);
}
static u32 sd_pull(Ds &d, int n, u32 bytes) {
    Sd &s = d.dsi->sd[n];
    if (s.doing != 1 || !s.have) return 0;
    u32 v = 0;
    memcpy(&v, s.buf + s.at, bytes);
    s.at += bytes;
    if (s.at >= 512) sd_moved(d, n);
    return v;
}
static void sd_push(Ds &d, int n, u32 v, u32 bytes) {  // (the first block is put here before the command that writes it)
    Sd &s = d.dsi->sd[n];
    if (s.doing == 1 || s.at >= 512) return;
    memcpy(s.buf + s.at, &v, bytes);
    s.at += bytes;
    if (s.at >= 512 && s.doing == 2 && s.have) sd_moved(d, n);
}

static void sd_command(Ds &d, int n) {
    Sd &s = d.dsi->sd[n];
    const u32 cmd = s.reg[0], idx = cmd & 0x3f, param = s.reg[2] | (u32)s.reg[3] << 16;
    if (n || (s.reg[1] & 0xf) != 1) {  // no card in the slot, and no wireless of the new kind
        s.err = 0x2000 | 1;
        return sd_say(d, n, S_LATE);
    }
    const u32 card = 0x100 | (u32)s.state << 9;
    memset(s.resp, 0, 16);
    put32(s.resp, card);
    auto move = [&](int way, u32 blocks) {
        s.doing = way, s.blocks = std::max(blocks, 1u), s.have = 0, s.ending = false;
        if (way == 2 && s.at >= 512) return sd_moved(d, n);
        sd_soon(d, s.block_at, k_block);
    };
    static u8 blank[512];
    s.data = nullptr;
    switch (idx) {
    case 1: put32(s.resp, 0x80ff8080); break;
    case 2: case 10: memcpy(s.resp, k_disk_id[0], 16); break;
    case 9: memcpy(s.resp, k_disk_id[1], 16); break;
    case 8: s.data = blank, move(1, 1); break;
    case 12:
        if (s.doing) s.doing = 0, s.have = s.at = 0, s.ending = false, s.block_at = ~0ull;
        break;
    case 17: case 18: case 24: case 25: {
        const bool many = idx == 18 || idx == 25;
        s.lba = param / 512;
        move(idx < 20 ? 1 : 2, many ? (s.reg[4] & 0x100 ? s.reg[5] : 0xffffffff) : 1);
        disk_log(d, idx < 20 ? "read" : "written", s.lba, many ? s.reg[5] : 1);
        break;
    }
    case 0: case 3: case 6: case 7: case 13: case 16: case 23: case 55: break;
    default: log("[dsi] the internal memory's command %u (%08x) isn't known\n", idx, param); break;
    }
    sd_say(d, n, S_ANSWER);
}

void sd_run(Ds &d) {
    for (int n = 0; n < 2; n++) {
        Sd &s = d.dsi->sd[n];
        if (d.sys_cycles >= s.cmd_at) s.cmd_at = ~0ull, sd_command(d, n);
        if (d.sys_cycles >= s.block_at) {
            s.block_at = ~0ull;
            if (s.ending) s.ending = false, s.doing = 0, sd_say(d, n, S_END);
            else if (s.doing) sd_block(d, n);
        }
    }
}

u16 sd_read16(Ds &d, int n, u32 o) {
    Sd &s = d.dsi->sd[n];
    o &= 0x1fe;
    const bool full = s.doing == 1 && s.have, wants = s.doing == 2 && s.have;
    switch (o) {
    case 0x02: return (u16)((s.reg[1] & 0xf) | (n ? 0x100 : 0x200));  // (how many ports it has: the driver leaves it alone at 0)
    case 0x0c: case 0x0e: case 0x10: case 0x12: case 0x14: case 0x16: case 0x18: case 0x1a: return (u16)(s.resp[o - 0x0c] | s.resp[o - 0x0b] << 8);
    case 0x1c: return (u16)((s.status & 0x31d) | (n || (s.reg[1] & 0xf) != 1 ? 0 : 0xa0));
    case 0x1e: {
        const bool busy = s.cmd_at != ~0ull;
        return (u16)((s.status >> 16 & 0x837f) | (s.doing == 2 ? 0 : 0x80) | (busy || s.doing ? 0x4000 : 0x2000));
    }
    case 0x20: return (u16)s.mask;
    case 0x22: return (u16)(s.mask >> 16);
    case 0x2c: return (u16)(s.err | 0x2000);
    case 0x2e: return 0;
    case 0x30: return (u16)sd_pull(d, n, 2);
    case 0xe0: return s.reg[o / 2] | 6;
    case 0x100: return (u16)((s.irq32 & 0x1802) | (wide32(s) && full ? 0x100 : 0) | (wide32(s) && s.doing != 1 && s.at ? 0x200 : 0));
    case 0x10c: case 0x10e: return 0;
    default: return s.reg[o / 2];
    }
}
u32 sd_read32(Ds &d, int n, u32 o) {
    if (o == 0x10c) return sd_pull(d, n, 4);
    return sd_read16(d, n, o) | (u32)sd_read16(d, n, o + 2) << 16;
}
void sd_write16(Ds &d, int n, u32 o, u16 v, u16 mask) {
    Sd &s = d.dsi->sd[n];
    o &= 0x1fe;
    auto merge = [&](u16 old) { return (u16)((old & ~mask) | (v & mask)); };
    switch (o) {
    case 0x00:
        s.reg[0] = merge(s.reg[0]);
        s.err = 0;
        return sd_soon(d, s.cmd_at, k_answer);
    case 0x08:
        s.reg[4] = merge(s.reg[4]);
        if (v & 1 && s.doing) s.blocks = 1, s.have = s.at = 0, s.ending = true, sd_soon(d, s.block_at, k_answer);  // (told to stop)
        return;
    case 0x1c: s.status &= v | ~(u32)mask | 0xffff0000; return sd_irq(d, n);  // (a 0 clears it)
    case 0x1e: s.status &= (u32)(v | (u16)~mask) << 16 | 0xffff; return sd_irq(d, n);
    case 0x20: s.mask = (s.mask & 0xffff0000) | merge((u16)s.mask); return sd_irq(d, n);
    case 0x22: s.mask = (s.mask & 0xffff) | (u32)merge((u16)(s.mask >> 16)) << 16; return sd_irq(d, n);
    case 0x30: return sd_push(d, n, v, 2);
    case 0xe0:
        s.reg[o / 2] = merge(s.reg[o / 2]);
        if (!(v & 1)) s.doing = 0, s.have = s.at = 0, s.status = 0, s.block_at = s.cmd_at = ~0ull;
        return;
    case 0x100:
        s.irq32 = merge(s.irq32) & 0x1802;
        if ((v & mask & 0x400) && s.doing != 1) s.at = 0;
        return sd_irq(d, n);
    case 0x10c: case 0x10e: return;
    default: s.reg[o / 2] = merge(s.reg[o / 2]); return;
    }
}
void sd_write32(Ds &d, int n, u32 o, u32 v) {
    if (o == 0x10c) return sd_push(d, n, v, 4);
    sd_write16(d, n, o, (u16)v, 0xffff);
    sd_write16(d, n, o + 2, (u16)(v >> 16), 0xffff);
}

}  // namespace ds
