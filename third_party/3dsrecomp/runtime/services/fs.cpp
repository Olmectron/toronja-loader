// fs:USER: RomFS from romfs.bin, save data / extdata / sdmc in host folders.
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#include "../cloud.h"
#include "../loader.h"
#include "../patch.h"
#include "../service.h"
#include "../trace.h"
#include "services.h"

namespace stacks {
void save_written(const std::string &path);  // (runtime/stacks.h)
}

namespace fsys = std::filesystem;

#ifdef __WIIU__
namespace wiiu {
void note(const char *fmt, ...);  // frontend_wiiu.cpp
void fs_begin(u32 op);
void fs_end();
void romfs_begin();  // the game data's reads: a lock of their own (frontend_wiiu.cpp)
void romfs_end();
void direct_read_open(const char *path, int fd, u64 size);  // direct_read.cpp
bool direct_read(void *dst, u32 len, u64 off);
long save_write(int fd, const void *data, u32 len, u64 at);  // save_storage.cpp
void save_resize(int fd, u64 size);
void save_dirty();
// the game's save files held in memory, written out by the card thread (save_storage.cpp)
struct SaveFile;
std::shared_ptr<SaveFile> save_file_open(const std::string &path, int fd);
void save_file_close(SaveFile &f);
long save_file_read(SaveFile &f, void *to, u32 len, u64 at);
long save_file_write(SaveFile &f, const void *from, u32 len, u64 at);
u64 save_file_size(SaveFile &f);
void save_file_resize(SaveFile &f, u64 size);
void save_settle(const std::string &prefix, bool forget);
}
using wiiu::save_write;
using wiiu::save_resize;
#define FS_NOTE(...) wiiu::note(__VA_ARGS__)
#define SAVE_DIRTY() wiiu::save_dirty()
#define SAVE_SETTLE(prefix, forget) wiiu::save_settle(prefix, forget)
// a file operation of the game's: it takes its turn with the others, and a frozen game reports which one it's stuck in. Reads of the game's RomFS (0x0802, read
// only, from the title's content) take turns only among themselves, so a save being written out or flushed (seconds, for game T) never holds up loading.
struct FsIo {
    const bool romfs;
    explicit FsIo(u32 op) : romfs(op == 0x0802) { romfs ? wiiu::romfs_begin() : wiiu::fs_begin(op); }
    ~FsIo() { romfs ? wiiu::romfs_end() : wiiu::fs_end(); }
};
#else
#define FS_NOTE(...)
#define SAVE_DIRTY()
#define SAVE_SETTLE(prefix, forget)
struct FsIo {
    explicit FsIo(u32) {}
};
static long save_write(int fd, const void *data, u32 len, u64 at) { return pwrite(fd, data, len, (off_t)at); }
static void save_resize(int fd, u64 size) {
    if (ftruncate(fd, (off_t)size)) {
    }
}
#endif

namespace kernel {

static u32 fs_err(u32 desc, u32 summary, u32 level = 25) { return (level << 27) | (summary << 21) | (17 << 10) | desc; }
static const u32 ERR_FILE_NOT_FOUND = fs_err(112, 4);
static const u32 ERR_PATH_NOT_FOUND = fs_err(113, 4);
static const u32 ERR_NOT_FOUND = fs_err(120, 4);
static const u32 ERR_NOT_FORMATTED = fs_err(340, 5);
static const u32 ERR_FILE_EXISTS = fs_err(180, 1);
static const u32 ERR_DIR_EXISTS = fs_err(185, 1);
static const u32 ERR_ARCHIVE = fs_err(101, 4);
static const u32 ERR_UNSUPPORTED = fs_err(760, 6, 28);

}  // namespace kernel
extern std::string g_save_base;
namespace kernel {

std::string save_root() {
    char tid[32];
    snprintf(tid, sizeof tid, "%016llx", (unsigned long long)g_game.program_id);
    return g_save_base + "/" + std::string(tid);
}

int g_save_slot = 1;
std::string save_data_root() { return g_save_slot > 1 && g_save_slot <= 9 ? save_root() + "/slot" + std::to_string(g_save_slot) : save_root(); }

}  // namespace kernel
// Held while the game writes its save, and while cloud saves read it (runtime/cloud.mm): never half a write
static std::mutex g_save_mx;
void save_lock() { g_save_mx.lock(); }
void save_unlock() { g_save_mx.unlock(); }
namespace kernel {
// A change to the game's own save (savedata/, extdata/): cloud saves upload it a little later
static void save_changed(const std::string &path) {
    SAVE_DIRTY();
    static const std::string root = save_data_root() + "/";
    if (path.compare(0, root.size(), root)) return;
    stacks::save_written(path);  // (before the cloud copy is made: the stacks file goes with the save)
    cloud_save_written();
}

// ---- paths
struct LowPath {
    u32 type = 1;
    std::vector<u8> data;
    std::string str() const {
        if (type == 3) return std::string(data.begin(), std::find(data.begin(), data.end(), 0));
        if (type == 4) {
            std::string s;
            for (size_t i = 0; i + 1 < data.size(); i += 2) {
                u16 ch = data[i] | (data[i + 1] << 8);
                if (!ch) break;
                if (ch < 0x80) s += (char)ch;
                else if (ch < 0x800) {
                    s += (char)(0xC0 | (ch >> 6));
                    s += (char)(0x80 | (ch & 0x3F));
                } else {
                    s += (char)(0xE0 | (ch >> 12));
                    s += (char)(0x80 | ((ch >> 6) & 0x3F));
                    s += (char)(0x80 | (ch & 0x3F));
                }
            }
            return s;
        }
        if (type == 1) return "";
        std::string s;  // binary: hex
        char b[4];
        for (u8 c : data) {
            snprintf(b, sizeof b, "%02x", c);
            s += b;
        }
        return s;
    }
    u32 word(int i) const {
        u32 v = 0;
        if ((size_t)(4 * i + 4) <= data.size()) memcpy(&v, &data[4 * i], 4);
        return le32(v);
    }
};

static LowPath read_path(u32 type, u32 size, u32 ptr) {
    LowPath p;
    p.type = type;
    if (size && ptr) p.data.assign(gptr(ptr), gptr(ptr) + size);
    return p;
}

static std::string sanitize(const std::string &s) {
    // resolve . and .. (homebrew passes paths like /3ds/../rom.nes), never leaving the archive folder
    std::vector<std::string> parts;
    for (const auto &part : fsys::path(s)) {
        std::string q = part.string();
        if (q == "/" || q == "." || q.empty()) continue;
        if (q == "..") {
            if (!parts.empty()) parts.pop_back();
            continue;
        }
        parts.push_back(q);
    }
    std::string out;
    for (auto &q : parts) out += "/" + q;
    return out;
}

// ---- archives
struct Archive {
    u32 id;
    std::string host;  // host folder for directory-backed archives, or the RomFS image of a system archive
    bool romfs = false;
    bool dlc = false;  // add-on content: its contents' RomFS images are dlc_<content index>.romfs (builder/dumps.py, open_part)
};

// System archives (NCCH archive 0x2345678A) come from system_archives/<title id>.romfs, next to the game files
// in the working directory or in the source tree (tools/import_system_archives.py makes them).
static std::string system_archive_path(u64 tid) {
    char name[64];
    snprintf(name, sizeof name, "%016llx.romfs", (unsigned long long)tid);
    #ifdef __WIIU__
    if (fsys::exists(g_game.dir + "/" + name)) return g_game.dir + "/" + name;
    return "";  // the others are relative to the working directory, which on the console is the SD card
#endif
    for (std::string dir : {g_game.dir + "/../system_archives/", g_game.dir + "/system_archives/", std::string("system_archives/")
#if defined(__SWITCH__) || defined(TORONJA_DESKTOP)
                            , std::string(CARD "/3ds-nx/system_archives/")  // (one set for every game: the NRO with no game inside)
#endif
#ifdef RECOMP_SOURCE_DIR
                            , std::string(RECOMP_SOURCE_DIR "/system_archives/")
#endif
         }) {
        if (fsys::exists(dir + name)) return dir + name;
    }
#if (defined(__SWITCH__) || defined(TORONJA_DESKTOP)) && defined(RECOMP_UNIVERSAL)
    // The NRO with no game inside, on a card without the 3DS's own: the open stand-in (port/direct/system_files.cpp writes them), so
    // that a game asking for the font or the Mii data goes on instead of stopping. The fonts of the other regions get the one there is
    {
        u64 as = tid;
        if (tid == 0x0004009B00014102ull || tid == 0x0004009B00014202ull || tid == 0x0004009B00014302ull) as = 0x0004009B00014002ull;
        snprintf(name, sizeof name, "%016llx.romfs", (unsigned long long)as);
        const std::string open = std::string(CARD "/3ds-nx/system_archives/open/") + name;
        if (fsys::exists(open)) {
            static u64 said[8];
            static int count;
            if (std::find(said, said + count, tid) == said + count && count < 8) {
                said[count++] = tid;
                LOG("[fs] system archive %016llx: the open stand-in (the 3DS's own isn't in sdmc:/3ds-nx/system_archives)\n", (unsigned long long)tid);
            }
            return open;
        }
    }
#endif
    return "";
}

std::vector<u8> system_archive_file(u64 tid, const std::string &want) {
    std::string host = system_archive_path(tid);
    FILE *f = host.empty() ? nullptr : fopen(host.c_str(), "rb");
    if (!f) return {};
    std::vector<u8> d;
    u8 buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) d.insert(d.end(), buf, buf + n);
    fclose(f);
    size_t base = d.size() >= 4 && !memcmp(d.data(), "IVFC", 4) ? 0x1000 : 0;  // level 3 image
    auto u = [&](size_t o) { u32 v = 0; if (base + o + 4 <= d.size()) memcpy(&v, &d[base + o], 4); return le32(v); };
    u32 dmo = u(0x0C), fmo = u(0x1C), dato = u(0x24);
    auto name = [&](size_t o, u32 len) {
        std::string s;
        for (u32 i = 0; i + 1 < len && base + o + i < d.size(); i += 2) s += (char)d[base + o + i];
        return s;
    };
    std::vector<u8> out;
    std::function<void(u32, std::string)> walk = [&](u32 dir, std::string path) {
        for (u32 fe = u(dmo + dir + 12); fe != 0xFFFFFFFF && out.empty(); fe = u(fmo + fe + 4)) {
            if (path + "/" + name(fmo + fe + 32, u(fmo + fe + 28)) != want) continue;
            u64 off = base + dato + ((u64)u(fmo + fe + 8) | (u64)u(fmo + fe + 12) << 32);
            u64 size = (u64)u(fmo + fe + 16) | (u64)u(fmo + fe + 20) << 32;
            if (off + size <= d.size()) out.assign(d.begin() + off, d.begin() + off + size);
        }
        for (u32 c = u(dmo + dir + 8); c != 0xFFFFFFFF && out.empty(); c = u(dmo + c + 4))
            walk(c, path + "/" + name(dmo + c + 24, u(dmo + c + 20)));
    };
    walk(0, "");
    return out;
}

static std::map<u64, Archive> archives;
static u64 next_archive = 1;

static int romfs_fd = -1;
static u64 romfs_size;
static u64 romfs_at;  // where the image starts in its file: 0 but for one inside a .3ds (GameInfo::romfs_file)

// the update's RomFS, for the mods' look at it
static int update_fd = -1;
static u64 update_at, update_size;

// pread, of a RomFS image when fd is its file
static ssize_t image_pread(int fd, void *to, size_t n, off_t at) {
    return pread(fd, to, n, (off_t)((fd == romfs_fd ? romfs_at : fd == update_fd ? update_at : 0) + at));
}

// A RomFS image beside the game's files, or inside another file (GameInfo::parts): opened, with where it starts and its size. -1: there is none
static int open_part(const std::string &name, u64 &at, u64 &size) {
    const auto it = g_game.parts.find(name);
    const int fd = open(it == g_game.parts.end() ? (g_game.dir + "/" + name).c_str() : it->second.file.c_str(), O_RDONLY);
    struct stat st = {};
    if (fd >= 0) fstat(fd, &st);
    at = it == g_game.parts.end() ? 0 : it->second.at, size = it == g_game.parts.end() ? (u64)st.st_size : it->second.size;
    return fd;
}

// RomFS index, for logging which files the game reads
struct RomfsFile {
    u64 off, size;
    std::string path;
};
static std::vector<RomfsFile> romfs_index;
// RECOMP_ROMFS_SWAP="A=B,...": every RomFS file whose name contains A gets the data of the file named with B
// instead (by rewriting its metadata entry as the game reads it), e.g. FirstStage=CaveInkStage to load another
// level in place of World 1-1 when testing.
struct RomfsPatch { u64 at; u8 bytes[16]; };
static std::vector<RomfsPatch> romfs_patches;
// RECOMP_ROMFS_REPLACE="<path>=<host file>,...": serve a host file in place of a RomFS file (for mods and tests).
// Its data is placed past the end of the image, where reads are redirected to the host file.
// RECOMP_MODS_DIR (the port sets it, e.g. sdmc:/3ds-nx/mods): <dir>/<title id>/romfs/<path> replaces that file of the RomFS the same
// way, as Luma3DS's LayeredFS does (names matched without regard to case); one the update's RomFS has, in that one (update_layer); one
// neither has is added (romfs_add_files). RECOMP_MOD_ROOTS: more folders like <dir>/<title id>, separated by ';', each over the last.
// A host file is opened when the game reads it, and only a few are kept open (romfs_extra_read).
struct RomfsExtra {
    u64 off, size;
    std::string host;
    int fd = -1;
    u64 last_read = 0;
};
static std::vector<RomfsExtra> romfs_extra;
// With files the game's RomFS doesn't have (romfs_add_files): what the game reads before the files' data, the header and the tables with
// them, and how much further that data is for it. Every other place here is the image's own
static std::vector<u8> romfs_front;
static u64 romfs_shift;
// the update's RomFS (update_romfs.bin, which the game opens and lays over the base itself): its replaced files, and its size with them
struct RomfsLayer {
    std::vector<RomfsPatch> patches;
    std::vector<RomfsExtra> extra;
    u64 size = 0;
};
static RomfsLayer update_layer;
static std::mutex extra_mtx;

// a replaced file's bytes: the host file opened if it isn't (at most 16 kept open, the least recently read closed)
static s64 romfs_extra_read(RomfsExtra &x, void *dst, u64 len, u64 at) {
    std::lock_guard<std::mutex> lk(extra_mtx);
    static u64 reads;
    static std::vector<RomfsExtra *> open_now;
    if (x.fd < 0) {
        if (open_now.size() >= 16) {
            auto lru = std::min_element(open_now.begin(), open_now.end(), [](RomfsExtra *a, RomfsExtra *b) { return a->last_read < b->last_read; });
            close((*lru)->fd);
            (*lru)->fd = -1;
            open_now.erase(lru);
        }
        x.fd = open(x.host.c_str(), O_RDONLY);
        if (x.fd < 0) {
            LOG("[mods] can't open %s\n", x.host.c_str());
            return 0;
        }
        open_now.push_back(&x);
    }
    x.last_read = ++reads;
    return pread(x.fd, dst, (size_t)len, (off_t)at);
}

// A read of a RomFS image at pos (n bytes read into guest dst), with what replaces its files: their data past the image's end, and the
// metadata entries pointing there
static void romfs_overlay(std::vector<RomfsExtra> &extra, const std::vector<RomfsPatch> &patches, u32 dst, u32 len, u64 pos, s64 &n) {
    for (auto &x : extra)
        if (pos >= x.off && pos < x.off + x.size) n = romfs_extra_read(x, gptr(dst), std::min<u64>(len, x.off + x.size - pos), pos - x.off);
    for (auto &p : patches)
        for (u32 i = 0; i < 16; i++)
            if (p.at + i >= pos && p.at + i < pos + (u64)std::max<s64>(n, 0)) w8(dst + (u32)(p.at + i - pos), p.bytes[i]);
}

#ifndef __WIIU__  // (there the image is read past the system's own cache: direct_read)
// Small reads of the image go through its last 64 KB pieces, the 48 read last (3 MB). A game that changes from one part of its world to
// the next opens the same sixteen files of a few hundred bytes each time, all of them within 130 KB: sixteen trips to the card, half a
// millisecond or more each on a console, that the picture waits for; and a stream of sound comes 16 KB at a time.
// here: only what is in memory, and nothing waited for (-1: not all of it is)
static ssize_t near_pread(u8 *to, size_t n, u64 at, bool here = false) {
    constexpr size_t k_piece = 0x10000, k_pieces = 48;
    struct Piece {
        u64 at = ~0ull, used = 0;
        size_t have = 0;
        std::unique_ptr<u8[]> bytes;
    };
    static std::mutex m;
    static Piece pieces[k_pieces];
    static u64 uses;
    std::unique_lock<std::mutex> lk(m, std::defer_lock);
    if (here && !lk.try_lock()) return -1;
    if (!here) lk.lock();
    size_t done = 0;
    while (done < n) {
        const u64 piece = (at + done) & ~(u64)(k_piece - 1);
        Piece *p = nullptr, *oldest = pieces;
        for (Piece &x : pieces) {
            if (x.at == piece) p = &x;
            if (x.used < oldest->used) oldest = &x;
        }
        if (!p) {
            if (here) return -1;
            p = oldest;
            if (!p->bytes) p->bytes.reset(new (std::nothrow) u8[k_piece]);
            p->at = ~0ull;
            if (!p->bytes) return done ? (ssize_t)done : image_pread(romfs_fd, to, n, (off_t)at);
            const ssize_t got = image_pread(romfs_fd, p->bytes.get(), k_piece, (off_t)piece);
            if (got <= 0) return done ? (ssize_t)done : got;
            p->at = piece, p->have = (size_t)got;
        }
        p->used = ++uses;
        const size_t from = (size_t)(at + done - piece);
        if (from >= p->have) break;
        const size_t some = std::min(n - done, p->have - from);
        memcpy(to + done, p->bytes.get() + from, some);
        done += some;
        if (p->have < k_piece) break;  // (the image's end)
    }
    return (ssize_t)done;
}
#endif

// A read of the game's RomFS at pos, as the game sees it
static s64 romfs_read(u32 dst, u64 len, u64 pos) {
    s64 front = 0;
    if (pos < romfs_front.size()) {
        front = (s64)std::min<u64>(len, romfs_front.size() - pos);
        memcpy(gptr(dst), &romfs_front[(size_t)pos], (size_t)front);
        if ((u64)front == len) return front;
        dst += (u32)front, len -= (u64)front, pos += (u64)front;
    }
    pos -= romfs_shift;
    s64 n;
#ifdef __WIIU__
    if (wiiu::direct_read(gptr(dst), (u32)len, pos)) n = (s64)len;
    else
#else
    if (len <= 0x4000) n = near_pread((u8 *)gptr(dst), (size_t)len, pos);
    else
#endif
        n = image_pread(romfs_fd, gptr(dst), (size_t)len, (off_t)pos);
    romfs_overlay(romfs_extra, romfs_patches, dst, (u32)len, pos, n);
    return n < 0 ? n : front + n;
}

// The same without leaving the CPU to the game's other threads: nothing to read, or a small piece that is in memory. False: not so
static bool romfs_read_now(u32 dst, u64 len, u64 pos, s64 &n) {
    if (!len) return n = 0, true;
#ifndef __WIIU__
    if (len <= 0x4000 && romfs_front.empty() && romfs_extra.empty() && romfs_patches.empty()) return (n = near_pread((u8 *)gptr(dst), (size_t)len, pos, true)) >= 0;
#endif
    return false;
}

// the file at metadata entry `entry` of an image served from a host file: its data at `end` (past the image), `end` moved past it
static void romfs_replace_file(std::vector<RomfsExtra> &extra, std::vector<RomfsPatch> &patches, u64 &end, u32 fmeta_off, u32 data_off, u32 entry,
                               const std::string &host, u64 size) {
    RomfsExtra x;
    x.off = end, x.size = size, x.host = host;
    extra.push_back(std::move(x));
    RomfsPatch p;
    p.at = fmeta_off + entry + 8;
    const u64 fo = le64(end - data_off), sz = le64(size);
    memcpy(p.bytes, &fo, 8);
    memcpy(p.bytes + 8, &sz, 8);
    patches.push_back(p);
    end = (end + size + 0xFFF) & ~0xFFFull;
}

// A RomFS level 3 image's files: path ("/a/b.bin") -> the offset of its file metadata entry
static bool romfs_entries(int fd, u32 &fmeta_off, u32 &data_off, std::map<std::string, u32> &entry) {
    u8 hdr[0x28];
    if (image_pread(fd, hdr, 0x28, 0) != 0x28) return false;
    auto u32at = [](const u8 *b, size_t o) { u32 v; memcpy(&v, b + o, 4); return le32(v); };
    const u32 dmo = u32at(hdr, 0x0C), dml = u32at(hdr, 0x10);
    fmeta_off = u32at(hdr, 0x1C);
    const u32 fml = u32at(hdr, 0x20);
    data_off = u32at(hdr, 0x24);
    std::vector<u8> dm(dml), fm(fml);
    if (image_pread(fd, dm.data(), dml, dmo) != (ssize_t)dml || image_pread(fd, fm.data(), fml, fmeta_off) != (ssize_t)fml) return false;
    auto name = [](const std::vector<u8> &b, size_t o, u32 len) {
        std::string s;
        for (u32 i = 0; i + 1 < len && o + i < b.size(); i += 2) s += (char)b[o + i];
        return s;
    };
    auto ok_d = [&](u32 d) { return d != 0xFFFFFFFF && (size_t)d + 24 <= dm.size(); };
    auto ok_f = [&](u32 f) { return f != 0xFFFFFFFF && (size_t)f + 32 <= fm.size(); };
    std::function<void(u32, std::string, int)> walk = [&](u32 d, std::string path, int depth) {
        if (depth > 64) return;
        for (u32 f = u32at(dm.data(), d + 12); ok_f(f); f = u32at(fm.data(), f + 4))
            entry[path + "/" + name(fm, f + 32, u32at(fm.data(), f + 28))] = f;
        for (u32 c = u32at(dm.data(), d + 8); ok_d(c); c = u32at(dm.data(), c + 4))
            walk(c, path + "/" + name(dm, c + 24, u32at(dm.data(), c + 20)), depth + 1);
    };
    if (dm.size() >= 24) walk(0, "", 0);
    return true;
}

static std::string lower_path(std::string s) {
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static void list_files(const std::string &dir, const std::string &rel, std::vector<std::pair<std::string, std::string>> &out, int depth = 0) {
    if (depth > 64) return;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (dirent *de = readdir(d)) {
        const std::string n = de->d_name;
        if (n == "." || n == "..") continue;
        const std::string host = dir + "/" + n;
        struct stat st;
        if (stat(host.c_str(), &st)) continue;
        if (S_ISDIR(st.st_mode)) list_files(host, rel + "/" + n, out, depth + 1);
        else out.push_back({rel + "/" + n, host});
    }
    closedir(d);
}

static bool read_host(const std::string &path, std::vector<u8> &out) {
    const int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && st.st_size >= 0 && st.st_size <= (256 << 20);
    if (ok) {
        out.resize((size_t)st.st_size);
        for (size_t at = 0; ok && at < out.size();) {
            const ssize_t n = pread(fd, &out[at], std::min<size_t>(out.size() - at, 4u << 20), (off_t)at);
            ok = n > 0;
            if (ok) at += (size_t)n;
        }
    }
    close(fd);
    return ok;
}

// A RomFS file with a patch applied, written to `to`: from the mod's own copy of the file when it has one (own), else from the image
// (the update's, or the game's) by its metadata entry. The patch and the file it is for are remembered beside it, so it is
// made again only when one of them changes. Returns `to`, or "" when it couldn't be made (the log says why).
static std::string romfs_patched(const std::string &own, bool update, u32 fmeta_off, u32 data_off, u32 entry, const std::string &diff,
                                 const std::string &to) {
    std::vector<u8> p, data;
    if (!read_host(diff, p)) {
        LOG("[mods] can't read %s\n", diff.c_str());
        return "";
    }
    const int fd = update ? update_fd : romfs_fd;
    u8 at[16] = {};
    struct stat st = {};
    if (own.empty()) {
        if (image_pread(fd, at, 16, (off_t)(fmeta_off + entry + 8)) != 16) memset(at, 0, 16);
    } else if (stat(own.c_str(), &st) == 0) {
        memcpy(at, &st.st_size, std::min<size_t>(8, sizeof st.st_size)), memcpy(at + 8, &st.st_mtime, std::min<size_t>(8, sizeof st.st_mtime));
    }
    u64 off, size;
    memcpy(&off, at, 8), memcpy(&size, at + 8, 8);
    char key[64];
    snprintf(key, sizeof key, "%08x %08x %d", patch::crc32(p.data(), p.size()), patch::crc32(at, 16), (int)!own.empty());
    std::vector<u8> was;
    if (read_host(to + ".from", was) && std::string(was.begin(), was.end()) == key && stat(to.c_str(), &st) == 0) {
        return to;
    }
    std::string why;
    if (!own.empty()) {
        if (!read_host(own, data)) why = "the file can't be read";
    } else if (le64(size) > (256u << 20)) {
        why = "the file is too large to patch on the console: build the mod in with the tool";
    } else {
        data.resize((size_t)le64(size));
        for (size_t got = 0; why.empty() && got < data.size();) {
            const ssize_t n = image_pread(fd, &data[got], std::min<size_t>(data.size() - got, 4u << 20), (off_t)(data_off + le64(off) + got));
            if (n <= 0) why = "the file can't be read";
            else got += (size_t)n;
        }
    }
    if (why.empty()) why = patch::apply(data, p);
    if (why.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(to.substr(0, to.rfind('/')), ec);
        remove((to + ".from").c_str());
        FILE *f = fopen(to.c_str(), "wb");
        bool ok = f && fwrite(data.data(), 1, data.size(), f) == data.size();
        if (f) ok &= fclose(f) == 0;
        if (ok && (f = fopen((to + ".from").c_str(), "wb"))) fputs(key, f), fclose(f);
        if (!ok) why = "the patched file can't be written to the card";
    }
    if (!why.empty()) {
        LOG("[mods] %s: %s\n", diff.c_str(), why.c_str());
        return "";
    }
    LOG("[mods] patched: %s (%zu bytes)\n", to.c_str(), data.size());
    return to;
}

static std::u16string utf16(const std::string &s) {
    std::u16string o;
    for (size_t k = 0; k < s.size();) {
        const u8 c = s[k++];
        u32 v = c < 0x80 ? c : c < 0xE0 ? c & 0x1F : c < 0xF0 ? c & 0x0F : c & 7;
        for (int more = c < 0xC0 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3; more-- && k < s.size();) v = v << 6 | (s[k++] & 0x3F);
        if (v < 0x10000) o += (char16_t)v;
        else o += (char16_t)(0xD7C0 + (v >> 10)), o += (char16_t)(0xDC00 | (v & 0x3FF));
    }
    return o;
}

// Files the game's RomFS doesn't have (a mod's own, which its code asks for): the image's directory and file tables with them added, one
// after the other as in any image (an old SDK doesn't look at where the header says they are, only at their sizes), and the data after
// them. What the image's own entries say stays, with `romfs_patches`'s changes (nothing may replace a file after this)
static void romfs_add_files(const std::vector<std::pair<std::string, std::string>> &files, u64 &end) {
    u32 h[10];  // header size, then offset and size of: directory hashes, directories, file hashes, files; the data's offset
    if (image_pread(romfs_fd, h, sizeof h, 0) != (ssize_t)sizeof h) return;
    std::vector<u32> t[4];
    for (int k = 0; k < 4; k++) {
        const u32 at = le32(h[1 + 2 * k]), n = le32(h[2 + 2 * k]);
        t[k].resize(n / 4);
        if (n > 64u << 20 || n < 4 || image_pread(romfs_fd, t[k].data(), n / 4 * 4, at) != (ssize_t)(n / 4 * 4)) return;
        for (u32 &w : t[k]) w = le32(w);
    }
    auto &[dir_hash, dirs, file_hash, entries] = t;
    const u32 data_off = le32(h[9]), entries_at = le32(h[7]), entries_size = entries.size() * 4;
    for (const RomfsPatch &p : romfs_patches)
        if (p.at >= entries_at && p.at + 16 <= entries_at + (u64)entries_size)
            for (int k = 0; k < 4; k++) {
                u32 w;
                memcpy(&w, p.bytes + 4 * k, 4);
                entries[(p.at - entries_at) / 4 + k] = le32(w);
            }
    constexpr u32 none = ~0u;
    const auto name_at = [](const std::vector<u32> &v, u32 at) {  // of its length in bytes, with the name after it
        std::u16string n(v[at / 4] / 2, 0);
        if (at + 4 + n.size() * 2 <= v.size() * 4) memcpy(n.data(), (const u8 *)v.data() + at + 4, n.size() * 2);
        return n;
    };
    const auto lower = [](std::u16string n) {
        for (char16_t &c : n)
            if (c >= 'A' && c <= 'Z') c += 32;
        return n;
    };
    const auto add = [&](std::vector<u32> &v, std::vector<u32> &hash, u32 words, u32 parent, const std::u16string &n) {
        const u32 at = v.size() * 4;
        v.resize(v.size() + words + 1 + (n.size() + 1) / 2);
        u32 x = parent ^ 123456789;
        for (char16_t c : n) x = (x >> 5 | x << 27) ^ c;
        u32 &first = hash[x % hash.size()];
        v[at / 4] = parent, v[at / 4 + 1] = none;
        v[at / 4 + words - 1] = first, first = at;
        v[at / 4 + words] = n.size() * 2;
        memcpy((u8 *)v.data() + at + words * 4 + 4, n.data(), n.size() * 2);
        return at;
    };
    const auto last = [&](std::vector<u32> &v, u32 at, u32 next) {  // the end of a chain of brothers, to join the new one to
        while (v[(at + next) / 4] != none) at = v[(at + next) / 4];
        return at;
    };
    u32 n = 0;
    for (const auto &[path, host] : files) {
        struct stat st;
        if (stat(host.c_str(), &st)) continue;
        u32 dir = 0;
        size_t from = 1;
        for (size_t to; (to = path.find('/', from)) != std::string::npos; from = to + 1) {
            const std::u16string want = utf16(path.substr(from, to - from));
            u32 c = dirs[dir / 4 + 2];
            while (c != none && lower(name_at(dirs, c + 20)) != lower(want)) c = dirs[c / 4 + 1];
            if (c == none) {
                c = add(dirs, dir_hash, 5, dir, want);
                dirs[c / 4 + 2] = dirs[c / 4 + 3] = none;
                if (dirs[dir / 4 + 2] == none) dirs[dir / 4 + 2] = c;
                else dirs[last(dirs, dirs[dir / 4 + 2], 4) / 4 + 1] = c;
            }
            dir = c;
        }
        const u32 f = add(entries, file_hash, 7, dir, utf16(path.substr(from)));
        const u64 at = end - data_off, size = (u64)st.st_size;
        entries[f / 4 + 2] = (u32)at, entries[f / 4 + 3] = (u32)(at >> 32), entries[f / 4 + 4] = (u32)size, entries[f / 4 + 5] = (u32)(size >> 32);
        if (dirs[dir / 4 + 3] == none) dirs[dir / 4 + 3] = f;
        else entries[last(entries, dirs[dir / 4 + 3], 4) / 4 + 1] = f;
        RomfsExtra x;
        x.off = end, x.size = size, x.host = host;
        romfs_extra.push_back(std::move(x));
        end = (end + size + 0xFFF) & ~0xFFFull;
        n++;
    }
    if (!n) return;
    u64 at = le32(h[1]);
    std::vector<u8> front((size_t)at);
    if (at < sizeof h || at > 0x1000 || image_pread(romfs_fd, front.data(), front.size(), 0) != (ssize_t)front.size()) return;
    for (int k = 0; k < 4; k++) {
        h[1 + 2 * k] = le32((u32)at), h[2 + 2 * k] = le32((u32)t[k].size() * 4);
        for (u32 &w : t[k]) w = le32(w);
        front.resize(front.size() + t[k].size() * 4);
        memcpy(&front[(size_t)at], t[k].data(), t[k].size() * 4);
        at = front.size();
    }
    front.resize((size_t)((at + 0xFFF) & ~0xFFFull) + data_off % 0x1000);  // (the data as it is aligned in the image)
    h[9] = le32((u32)front.size());
    memcpy(front.data(), h, sizeof h);
    romfs_shift = front.size() - data_off;
    romfs_front.swap(front);
    LOG("[mods] %u files the game's RomFS didn't have added to it\n", n);
}

// RECOMP_MODS_DIR's <title id>/romfs/ and then each of RECOMP_MOD_ROOTS's: each file there replaces the game's file of that path (the
// update's, when the update has it), or is added
static void load_romfs_mods() {
    if (!g_game.code_patch.empty()) LOG("[mods] %s\n", g_game.code_patch.c_str());  // (loader.cpp's, before there was a log)
    struct stat st;
    auto folder = [&](const std::string &p) { return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); };
    std::vector<std::string> tops;
    if (const char *md = getenv("RECOMP_MODS_DIR"); md && *md) {
        char tid[17];
        snprintf(tid, sizeof tid, "%016llX", (unsigned long long)g_game.program_id);
        tops.push_back(std::string(md) + "/" + tid);
        if (!folder(tops[0])) tops[0] = std::string(md) + "/" + lower_path(tid);
    }
    if (const char *more = getenv("RECOMP_MOD_ROOTS")) {
        const std::string list = more;
        for (size_t s = 0; s < list.size();) {
            const size_t e = std::min(list.find(';', s), list.size());
            if (e > s) tops.push_back(list.substr(s, e - s));
            s = e + 1;
        }
    }
    std::vector<std::string> with;  // the ones with something for the RomFS. romfs_ext: patches to its files, as emulators have them
    for (const std::string &top : tops)
        if (folder(top + "/romfs") || folder(top + "/romfs_ext")) with.push_back(top);
    if (with.empty()) return;
    // the images' files, by path and by path in lower case (an SD card's names needn't match the RomFS's case)
    std::map<std::string, u32> base, upd;
    std::map<std::string, std::string> base_lc, upd_lc;
    u32 bfo, bdo, ufo = 0, udo = 0;
    romfs_entries(romfs_fd, bfo, bdo, base);
    for (auto &kv : base) base_lc.emplace(lower_path(kv.first), kv.first);
    update_fd = open_part("update_romfs.bin", update_at, update_size);
    u64 upd_end = 0;
    if (update_fd >= 0) {
        upd_end = (update_size + 0xFFF) & ~0xFFFull;
        romfs_entries(update_fd, ufo, udo, upd);
        for (auto &kv : upd) upd_lc.emplace(lower_path(kv.first), kv.first);
    }
    auto find = [](const std::map<std::string, u32> &m, const std::map<std::string, std::string> &lc, const std::string &path) -> const u32 * {
        auto it = m.find(path);
        if (it != m.end()) return &it->second;
        auto jt = lc.find(lower_path(path));
        return jt == lc.end() ? nullptr : &m.at(jt->second);
    };
    std::map<std::string, std::pair<std::string, std::string>> files;  // by path in lower case: RomFS path, host file
    for (const std::string &top : with) {
        std::vector<std::pair<std::string, std::string>> own, diffs;
        list_files(top + "/romfs", "", own);
        list_files(top + "/romfs_ext", "", diffs);
        std::sort(diffs.begin(), diffs.end());
        for (auto &f : own) files[lower_path(f.first)] = f;
        // a patched file is made once, into <the mod's folder>/patched/, and replaces the game's like any other
        for (auto &[path, host] : diffs) {
            if (!patch::known(path)) continue;
            const std::string name = path.substr(0, path.size() - 4);
            const u32 *u = upd.empty() ? nullptr : find(upd, upd_lc, name), *b = u ? nullptr : find(base, base_lc, name);
            const auto was = files.find(lower_path(name));
            if (!u && !b && was == files.end()) {
                LOG("[mods] %s: the game's RomFS has no such file, the patch left out\n", name.c_str());
                continue;
            }
            const std::string out = romfs_patched(was != files.end() ? was->second.second : "", u != nullptr, u ? ufo : bfo, u ? udo : bdo,
                                                  u ? *u : b ? *b : 0, host, top + "/patched" + name);
            if (!out.empty()) files[lower_path(name)] = {name, out};
        }
    }
    u64 end = (romfs_size + 0xFFF) & ~0xFFFull;
    u32 n_base = 0, n_upd = 0;
    std::vector<std::pair<std::string, std::string>> fresh;
    for (auto &[key, file] : files) {
        const auto &[path, host] = file;
        if (stat(host.c_str(), &st)) continue;
        if (const u32 *e = upd.empty() ? nullptr : find(upd, upd_lc, path)) {
            romfs_replace_file(update_layer.extra, update_layer.patches, upd_end, ufo, udo, *e, host, (u64)st.st_size);
            n_upd++;
        } else if (const u32 *e = find(base, base_lc, path)) {
            romfs_replace_file(romfs_extra, romfs_patches, end, bfo, bdo, *e, host, (u64)st.st_size);
            n_base++;
        } else {
            fresh.push_back(file);
        }
    }
    if (!fresh.empty()) romfs_add_files(fresh, end);
    if (n_base || !fresh.empty()) romfs_size = end;
    if (n_upd) update_layer.size = upd_end;
    std::string from;
    for (const std::string &top : with) from += (from.empty() ? "" : ", ") + top;
    LOG("[mods] %u romfs files replaced (%u in the update's RomFS), %u new, from %s\n", n_base + n_upd, n_upd, (unsigned)fresh.size(), from.c_str());
}

static void build_romfs_index() {
    std::vector<u8> hdr(0x28);
    if (image_pread(romfs_fd, hdr.data(), 0x28, 0) != 0x28) return;
    auto u32at = [](const std::vector<u8> &b, size_t o) { u32 v; memcpy(&v, &b[o], 4); return le32(v); };
    u32 dmeta_off = u32at(hdr, 0x0C), dmeta_len = u32at(hdr, 0x10);
    u32 fmeta_off = u32at(hdr, 0x1C), fmeta_len = u32at(hdr, 0x20);
    u32 data_off = u32at(hdr, 0x24);
    std::vector<u8> dm(dmeta_len), fm(fmeta_len);
    if (image_pread(romfs_fd, dm.data(), dmeta_len, dmeta_off) != (ssize_t)dmeta_len) return;
    if (image_pread(romfs_fd, fm.data(), fmeta_len, fmeta_off) != (ssize_t)fmeta_len) return;
    auto name = [](const std::vector<u8> &b, size_t o, u32 len) {
        std::string s;
        for (u32 i = 0; i + 1 < len; i += 2) s += (char)b[o + i];
        return s;
    };
    std::function<void(u32, std::string)> walk = [&](u32 d, std::string path) {
        u32 child = u32at(dm, d + 8), file = u32at(dm, d + 12);
        while (file != 0xFFFFFFFF) {
            u64 fo, fs;
            memcpy(&fo, &fm[file + 8], 8);
            memcpy(&fs, &fm[file + 16], 8);
            fo = le64(fo);
            fs = le64(fs);
            romfs_index.push_back({data_off + fo, fs, path + "/" + name(fm, file + 32, u32at(fm, file + 28))});
            file = u32at(fm, file + 4);
        }
        while (child != 0xFFFFFFFF) {
            walk(child, path + "/" + name(dm, child + 24, u32at(dm, child + 20)));
            child = u32at(dm, child + 4);
        }
    };
    walk(0, "");
    if (const char *rp = getenv("RECOMP_ROMFS_REPLACE")) {
        std::map<std::string, u32> entry;
        std::function<void(u32, std::string)> walk2 = [&](u32 d, std::string path) {
            for (u32 f = u32at(dm, d + 12); f != 0xFFFFFFFF; f = u32at(fm, f + 4))
                entry[path + "/" + name(fm, f + 32, u32at(fm, f + 28))] = f;
            for (u32 c = u32at(dm, d + 8); c != 0xFFFFFFFF; c = u32at(dm, c + 4))
                walk2(c, path + "/" + name(dm, c + 24, u32at(dm, c + 20)));
        };
        walk2(0, "");
        u64 end = (romfs_size + 0xFFF) & ~0xFFFull;
        std::string spec = rp;
        for (size_t pos = 0; pos < spec.size();) {
            size_t e = spec.find(',', pos);
            std::string item = spec.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            pos = e == std::string::npos ? spec.size() : e + 1;
            size_t eq = item.find('=');
            auto it = eq == std::string::npos ? entry.end() : entry.find(item.substr(0, eq));
            struct stat st;
            if (it == entry.end() || stat(item.substr(eq + 1).c_str(), &st)) {
                LOG("[fs] romfs replace: cannot use '%s'\n", item.c_str());
                continue;
            }
            romfs_replace_file(romfs_extra, romfs_patches, end, fmeta_off, data_off, it->second, item.substr(eq + 1), (u64)st.st_size);
            LOG("[fs] romfs replace: %s <- %s\n", it->first.c_str(), item.substr(eq + 1).c_str());
        }
        romfs_size = end;
    }
    load_romfs_mods();
    if (const char *sw = getenv("RECOMP_ROMFS_SWAP")) {
        std::map<std::string, u32> entry;  // path -> offset of its file metadata entry
        std::function<void(u32, std::string)> walk2 = [&](u32 d, std::string path) {
            for (u32 f = u32at(dm, d + 12); f != 0xFFFFFFFF; f = u32at(fm, f + 4))
                entry[path + "/" + name(fm, f + 32, u32at(fm, f + 28))] = f;
            for (u32 c = u32at(dm, d + 8); c != 0xFFFFFFFF; c = u32at(dm, c + 4))
                walk2(c, path + "/" + name(dm, c + 24, u32at(dm, c + 20)));
        };
        walk2(0, "");
        std::string spec = sw;
        for (size_t pos = 0; pos < spec.size();) {
            size_t e = spec.find(',', pos);
            std::string item = spec.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            pos = e == std::string::npos ? spec.size() : e + 1;
            size_t eq = item.find('=');
            if (eq == std::string::npos) continue;
            std::string from = item.substr(0, eq), to = item.substr(eq + 1);
            for (auto &[path, f] : entry) {
                size_t at = path.find(from);
                if (at == std::string::npos) continue;
                auto it = entry.find(path.substr(0, at) + to + path.substr(at + from.size()));
                if (it == entry.end()) continue;
                RomfsPatch p;
                p.at = fmeta_off + f + 8;
                memcpy(p.bytes, &fm[it->second + 8], 16);
                romfs_patches.push_back(p);
                LOG("[fs] romfs swap: %s -> %s\n", path.c_str(), it->first.c_str());
            }
        }
    }
    std::sort(romfs_index.begin(), romfs_index.end(), [](auto &a, auto &b) { return a.off < b.off; });
}

// a RomFS file by path ("/LayoutData/x.szs"), empty if missing (host side: HUD icons)
static std::mutex romfs_mtx;
static bool open_romfs() {
    std::lock_guard<std::mutex> lk(romfs_mtx);
    if (romfs_fd >= 0) return true;
    const bool inside = !g_game.romfs_file.empty();
    const int fd = open(inside ? g_game.romfs_file.c_str() : (g_game.dir + "/romfs.bin").c_str(), O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    fstat(fd, &st);
    romfs_size = inside ? g_game.romfs_size : (u64)st.st_size;
    romfs_at = inside ? g_game.romfs_at : 0;
    romfs_fd = fd;
#ifdef __WIIU__
    {
        FsIo io(0x0809);
        wiiu::direct_read_open((g_game.dir + "/romfs.bin").c_str(), fd, romfs_size);
    }
#endif
    build_romfs_index();
    return true;
}

std::vector<u8> romfs_file(const std::string &path) {
    if (!open_romfs()) return {};
    std::lock_guard<std::mutex> lk(romfs_mtx);
    for (const auto &f : romfs_index)
        if (f.path == path) {
            std::vector<u8> d(f.size);
            if (image_pread(romfs_fd, d.data(), f.size, (off_t)f.off) != (ssize_t)f.size) return {};
            return d;
        }
    return {};
}

static void log_romfs_read(u64 off) {
    if (!g_verbose) return;
    auto it = std::upper_bound(romfs_index.begin(), romfs_index.end(), off,
                               [](u64 v, const RomfsFile &f) { return v < f.off; });
    if (it == romfs_index.begin()) return;
    --it;
    static RomfsFile *last;
    if (off < it->off + it->size && &*it != last) {
        LOG("[fs] romfs: %s%s\n", it->path.c_str(), off == it->off ? "" : " (inside)");
        last = &*it;
    }
}

// A RomFS read takes as long as on a 3DS (the game card's latency and speed, as measured for Citra on an old 3DS
// and a 2DS: 94 ns per byte + 0.58 ms, at least 0.66 ms): the reading thread sleeps that long after the reply.
// Games load in the background and expect the rest of the frame to go on meanwhile; an instant read can finish a
// load before the code that started it has set up for its end (game A: game A's map process cleared
// its own "ready" flag after a synchronous load, leaving the village's bottom screen blank and untouchable).
// What the read itself took here (spent_ns) counts towards it: a console's storage is no faster than a game card.
// RECOMP_FS_DELAY=0 turns it off.
// Fast loads (fs_set_fast_loads, the game's option): 0 as on a 3DS; 1 and 2 the time per byte a half and a quarter of it; 3 only
// the least a read takes (0.66 ms), whatever its size. A read still takes some time in each, so a game that sets up for a load's
// end after starting it is still in time.
// The game's main thread is another matter: what it waits for here nobody sets up meanwhile, and its picture waits with it. A game that walks
// from one part of its world to the next makes thirty reads of a few bytes in a row in one frame of it: 0.66 ms each, two pictures lost
// at every one of those places with everything else idle (the user's video, 2026-12-28). So a small read of its own ends when it ends, and
// with fast loads any does.
constexpr u32 k_small_read = 0x4000;
static std::atomic<int> fast_loads{0};
static std::atomic<u64> romfs_bytes{0}, romfs_waited_ns{0};
void fs_set_fast_loads(int level) { fast_loads = level < 0 ? 0 : level > 3 ? 3 : level; }
void fs_romfs_stats(u64 &bytes, u64 &waited_ns) { bytes = romfs_bytes, waited_ns = romfs_waited_ns; }
static void romfs_read_delay(IPC &ipc, u32 len, u64 spent_ns) {
    static const bool on = !getenv("RECOMP_FS_DELAY") || atoi(getenv("RECOMP_FS_DELAY")) != 0;
    const int level = fast_loads;
    const u64 per_byte = level >= 3 ? 0 : (u64)len * 94 >> level;
    const u64 on_a_3ds = std::max<u64>(per_byte + 582778, 663124);
    romfs_bytes += len;
    if (current_thread()->id == 1 && (level || len <= k_small_read)) return;
    if (on && spent_ns < on_a_3ds) romfs_waited_ns += on_a_3ds - spent_ns, sleep_current(on_a_3ds - spent_ns, *ipc.lk);
}

// Making or deleting a whole save takes a 3DS a moment, and the thread that asked waits meanwhile. Answered at once, a game that does it in
// a thread of its own saw that thread end before the one that started it had gone on: it noted "under way" over the "done" and waited for
// the end for ever, on its "creating the game data" screen (2026-12-20). The thread sleeps after the reply, as after a read.
static void save_made_delay(IPC &ipc) {
    static const bool on = !getenv("RECOMP_FS_DELAY") || atoi(getenv("RECOMP_FS_DELAY")) != 0;
    if (on) sleep_current(50000000, *ipc.lk);
}

static std::string archive_dir(u32 id, const LowPath &p) {
    std::string root = save_data_root();
    switch (id) {
    case 4: return root + "/savedata";
    case 6:
    case 7: {
        char b[64];
        snprintf(b, sizeof b, "/extdata/%08x%08x", p.word(2), p.word(1));
        return (id == 7 ? g_save_base + "/shared" : root) + b;
    }
    case 8: {
        char b[64];
        snprintf(b, sizeof b, "/system/%08x%08x", p.word(1), p.word(0));
        return g_save_base + b;
    }
    case 9:  // SDMC
    case 10: // SDMCWriteOnly
        return g_save_base + "/sdmc";
    }
    return "";
}

// ---- file and directory sessions
struct FileSession : Service {
    int fd = -1;
    bool romfs = false, written = false;
    bool gamedata = false;  // read-only game data in a file of its own (an update's RomFS, DLC, system archives, ExeFS files): the RomFS's lock, never behind a save write-out
    bool update_romfs = false;  // the update's RomFS: mods' files laid over it (update_layer)
    u64 base = 0, size = 0;
    bool part = false;  // an image that may lie inside another file: from base, of size
    std::string path;
#ifdef __WIIU__
    std::shared_ptr<wiiu::SaveFile> held;  // a save file of the game's, in memory: no storage behind its reads and writes
#endif
    FileSession() : Service("fs file") {}
    ~FileSession() override {
#ifdef __WIIU__
        if (held) {
            wiiu::save_file_close(*held);
            if (written) SAVE_DIRTY();
            return;
        }
#endif
        if (fd >= 0 && !romfs) {
            FsIo io(gamedata ? 0x0802 : 0x0808);
            close(fd);
            if (written) SAVE_DIRTY();  // a file's last changes may only go out as it closes
        }
    }
    u64 file_size() {
        if (romfs) return size;
        if (part) return update_romfs ? std::max(size, update_layer.size) : size;
#ifdef __WIIU__
        if (held) return wiiu::save_file_size(*held);
#endif
        FsIo io(gamedata ? 0x0802 : 0x0804);
        struct stat st;
        fstat(fd, &st);
        return (u64)st.st_size;
    }
    void handle(IPC &ipc) override {
        switch (ipc.cmd()) {
        case 0x0802: {  // Read(offset u64, size, mapped buffer)
            u64 off = (u64)ipc[1] | ((u64)ipc[2] << 32);
            u32 len = ipc[3];
            u32 dst = ipc[5];
            s64 n;
            // Storage can take a long time to answer: the game's other threads run meanwhile, as they do on a 3DS (run_blocked)
            const auto began = std::chrono::steady_clock::now();
            if (!romfs || !romfs_read_now(dst, off >= size ? 0 : std::min<u64>(len, size - off), base + off, n)) run_blocked(*ipc.lk, [&] {
            if (romfs) {
                FsIo io(0x0802);
                if (base + off >= romfs_front.size()) log_romfs_read(base + off - romfs_shift);
                n = off >= size ? 0 : romfs_read(dst, std::min<u64>(len, size - off), base + off);
            } else {
#ifdef __WIIU__
                if (held) n = wiiu::save_file_read(*held, gptr(dst), len, off);
                else
#endif
                {
                    FsIo io(gamedata ? 0x0802 : 0x1802);
                    if (part) n = off >= size ? 0 : pread(fd, gptr(dst), (size_t)std::min<u64>(len, size - off), (off_t)(base + off));
                    else n = pread(fd, gptr(dst), len, (off_t)off);
                    if (update_romfs && !update_layer.patches.empty()) {
                        if (n < 0) n = 0;
                        romfs_overlay(update_layer.extra, update_layer.patches, dst, len, off, n);
                    }
                }
            }
            });
            const u64 spent_ns = (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count();
            if (trace::on.load(std::memory_order_relaxed)) {
                trace::add(trace::FILE_READ, romfs, len, trace::now() - spent_ns, trace::now());
                static u32 told;
                if (romfs && told < 6000) {
                    const u64 at = base + off - romfs_shift;
                    const auto it = std::upper_bound(romfs_index.begin(), romfs_index.end(), at, [](u64 v, const RomfsFile &f) { return v < f.off; });
                    told++;
                    LOG("[read] t%u %llx+%x %llu us %s +%llx\n", current_thread()->id, (unsigned long long)at, len, (unsigned long long)spent_ns / 1000,
                        it == romfs_index.begin() ? "(tables)" : (it - 1)->path.c_str(), it == romfs_index.begin() ? 0ull : (unsigned long long)(at - (it - 1)->off));
                }
            }
            if (n < 0) n = 0;
            if (g_verbose >= 2) LOG("[fs] read %s off %llx len %x -> %lld\n", romfs ? "romfs" : path.c_str(), (unsigned long long)off, len, (long long)n);
            ipc.ok(2, 2);
            ipc.set(2, (u32)n);
            ipc.set(3, (len << 4) | 0xC);
            ipc.set(4, dst);
            if (romfs) romfs_read_delay(ipc, len, spent_ns);
            break;
        }
        case 0x0803: {  // Write(offset u64, size, flush, mapped buffer)
            u64 off = (u64)ipc[1] | ((u64)ipc[2] << 32);
            u32 len = ipc[3];
            u32 src = ipc[6];
            ipc.lk->unlock();  // as for a read
            FS_NOTE("save: writing %x bytes to %s", len, path.c_str());
            save_lock();
            s64 n;
#ifdef __WIIU__
            if (held) n = wiiu::save_file_write(*held, gptr(src), len, off);
            else
#endif
            {
                FsIo io(0x0803);
                n = romfs ? 0 : save_write(fd, gptr(src), len, off);
            }
            save_unlock();
            FS_NOTE("save: written, %d", (int)n);
            ipc.lk->lock();
            if (n < 0) n = 0;
            if (g_verbose) LOG("[fs] write %s off %llx len %x\n", path.c_str(), (unsigned long long)off, len);
            if (!romfs && n > 0) {
                written = true;
                save_changed(path);
            }
            ipc.ok(2, 2);
            ipc.set(2, (u32)n);
            ipc.set(3, (len << 4) | 0xA);
            ipc.set(4, src);
            break;
        }
        case 0x0804:  // GetSize
            ipc.ok(3);
            ipc.set64(2, file_size());
            break;
        case 0x0805:  // SetSize
            if (!romfs) {
                save_lock();
#ifdef __WIIU__
                if (held) wiiu::save_file_resize(*held, (u64)ipc[1] | ((u64)ipc[2] << 32));
                else
#endif
                {
                    FsIo io(0x0805);
                    save_resize(fd, (u64)ipc[1] | ((u64)ipc[2] << 32));
                }
                save_unlock();
                written = true;
                save_changed(path);
            }
            ipc.ok();
            break;
        case 0x0808:  // Close
        case 0x0809:  // Flush
        case 0x080A:  // SetPriority
            ipc.ok();
            break;
        case 0x080B:
            ipc.ok(2);
            ipc.set(2, 0);
            break;
        case 0x080C:  // OpenLinkFile
            ipc.ok(1, 2);
            ipc.handles(2, {get_object_for(shared_from_this())}, true);
            break;
        default:
            unimplemented(ipc);
        }
    }
    static ObjPtr get_object_for(std::shared_ptr<Service> s) {
        auto ses = std::make_shared<Session>();
        ses->service = s;
        return ses;
    }
};

struct DirSession : Service {
    std::vector<fsys::directory_entry> entries;
    size_t pos = 0;
    DirSession() : Service("fs dir") {}
    void handle(IPC &ipc) override {
        FsIo io(0x2800);
        switch (ipc.cmd()) {
        case 0x0801: {  // Read(count, mapped buffer)
            u32 count = ipc[1];
            u32 dst = ipc[3];
            u32 n = 0;
            while (n < count && pos < entries.size()) {
                auto &e = entries[pos++];
                u32 a = dst + n * 0x228;
                memset(gptr(a), 0, 0x228);
                std::string name = e.path().filename().string();
                for (size_t i = 0; i < name.size() && i < 0x105; i++) w16(a + 2 * (u32)i, (u8)name[i]);
                std::string stem = e.path().stem().string(), ext = e.path().extension().string();
                for (size_t i = 0; i < 8 && i < stem.size(); i++) w8(a + 0x20C + (u32)i, (u8)toupper(stem[i]));
                for (size_t i = 1; i < 4 && i < ext.size(); i++) w8(a + 0x216 + (u32)i - 1, (u8)toupper(ext[i]));
                bool dir = e.is_directory();
                w8(a + 0x21C, dir);
                w8(a + 0x21E, !dir);
                w64(a + 0x220, dir ? 0 : (u64)e.file_size());
                n++;
            }
            VLOG("[fs] directory read %u into %08x (buffer %x bytes): %u%s%s\n", count, dst, ipc[2] >> 4, n, n ? ", first " : "", n ? entries[pos - n].path().filename().string().c_str() : "");
            ipc.ok(2, 2);
            ipc.set(2, n);
            ipc.set(3, ((count * 0x228) << 4) | 0xC);
            ipc.set(4, dst);
            break;
        }
        case 0x0802:
            ipc.ok();
            break;
        default:
            unimplemented(ipc);
        }
    }
};

// Shared extdata F000000B always exists on a console (made at system setup): it holds gamecoin.dat, the
// Play Coin counter, which some games read (or fail) without creating it.
// What an archive was formatted with: its size in bytes, how many directories and files it's for, and whether it keeps duplicate data. A game
// asks for these back (GetFormatInfo) and formats again when they aren't what it formats with: game Z2
// wiped its save at every start while the answer was the same four numbers for every game (2026-11-11). Kept in a file beside the archive's
// folder, in the byte order of the machine that formatted it, and read in either: a save made by the PC build read as no save on the Wii U
// (game P went to its language choice, 2026-11-13).
struct FormatInfo {
    u32 bytes = 0x20000, dirs = 0x10, files = 0x10, duplicate = 0;  // what's answered for an archive formatted before this was kept
};
static void keep_format_info(const std::string &dir, const FormatInfo &info) {
    if (FILE *f = fopen((dir + ".format").c_str(), "wb")) {
        fwrite(&info, sizeof info, 1, f);
        fclose(f);
    }
}
static FormatInfo format_info(const std::string &dir) {
    FormatInfo info, kept;
    if (FILE *f = fopen((dir + ".format").c_str(), "rb")) {
        if (fread(&kept, sizeof kept, 1, f) == 1) info = kept;
        fclose(f);
    }
    // the other byte order's: a count of directories or files, or the flag, reads as millions. shortcut: with all three zero nothing tells
    if ((info.dirs | info.files | info.duplicate) > 0xFFFF)
        info = {__builtin_bswap32(info.bytes), __builtin_bswap32(info.dirs), __builtin_bswap32(info.files), __builtin_bswap32(info.duplicate)};
    return info;
}

static void create_gamecoin(const std::string &dir) {
    fsys::create_directories(dir);
    struct { u32 magic; u16 coins, coins_today; u32 steps, last_steps; u16 year; u8 month, day; } gc{le32(0x4F00), le16(10), 0, 0, 0, le16(2014), 1, 1};
    if (FILE *f = fopen((dir + "/gamecoin.dat").c_str(), "wb")) {
        fwrite(&gc, sizeof gc, 1, f);
        fclose(f);
    }
    LOG("[fs] created shared extdata F000000B with gamecoin.dat (10 Play Coins)\n");
}

// Mii Maker's database (CFL_DB.dat, in the same extdata), with the console's own Miis put in, once a boot: games list them as Mii Maker's
// (game T's import, game M3's drivers). Laid out as the games' own Mii library writes it when it's missing, which this
// matches byte for byte: "CFOG", 100 Mii slots of 0x5C at 0x8, "CFHE" with 3000 empty hidden-Mii entries, a CRC-16 of all of it at 0xC81E
// (big-endian), then "CFRA" with its own CRC at 0xE4BE. A Mii already there with the same id and console stays where it is, a new one
// takes the first free place, and each is written naming the place it lies at (page and slot, in its third byte). A 3DS keeps a Mii at
// the place it names, and games find it again by that: game M1 shows no face on a save file whose Mii names a place where the
// database holds another Mii. So a Mii keeps its place from one start to the next, whatever else the console gains or loses. The
// player's own is placed first and always gets a place: with all hundred taken by others, the last.
static std::vector<int> mii_places;  // where each of console_miis() lies, or -1: every place was taken
static void sync_mii_db(const std::string &dir) {
    static bool done;
    if (done) return;
    done = true;
    int mine;
    const auto &miis = console_miis(&mine);
    mii_places.assign(miis.size(), -1);
    if (miis.empty()) return;
    const size_t players = mine < 0 ? 0 : (size_t)mine;  // as player_mii() has it
    const std::string path = dir + "/CFL_DB.dat";
    std::vector<u8> db(0x4BD20, 0);
    bool had = false;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        had = fread(db.data(), 1, db.size(), f) == db.size() && !memcmp(db.data(), "CFOG", 4);
        fclose(f);
    }
    auto put_crc = [&](u32 from, u32 at) {
        const u16 c = mii_crc16(&db[from], at - from);
        db[at] = (u8)(c >> 8);
        db[at + 1] = (u8)c;
    };
    if (!had) {
        std::fill(db.begin(), db.end(), 0);
        memcpy(&db[0], "CFOG\0\x01\0\0", 8);
        memcpy(&db[0x23F8], "CFHE\xff\xff\xff\xff", 8);
        for (u32 i = 0; i < 3000; i++) memcpy(&db[0x2400 + i * 0xE + 10], "\xff\x7f\xff\x7f", 4);
        memcpy(&db[0xC820], "CFRA", 4);
        put_crc(0xC820, 0xE4BE);
    }
    const std::vector<u8> before(db.begin(), db.begin() + 0xC820);
    // A Mii this port made from the console's own (frontend_switch.cpp names their maker "3dsnxMii") that the console no longer has
    // leaves the database: deleted in the console's Mii editor, or a stock Mii once the player has made one (and the stock Miis of
    // the first build with them, which came with new ids at every start: 12 in the database after two starts, 2026-12-10)
    for (int i = 0; i < 100; i++) {
        u8 *s = &db[8 + i * 0x5C];
        if (memcmp(s + 0x04, "3dsnxMii", 8)) continue;
        bool still = false;
        for (const auto &m : miis) still |= !memcmp(s + 0x0C, &m[0x0C], 10);
        if (!still) memset(s, 0, 0x5C);
    }
    u32 placed = 0;
    for (size_t k = 0; k < miis.size(); k++) {
        const size_t n = k == 0 ? players : k <= players ? k - 1 : k;  // the player's, then the rest in their order
        int slot = -1, empty = -1;
        for (int i = 0; i < 100 && slot < 0; i++) {
            const u8 *s = &db[8 + i * 0x5C];
            if (!memcmp(s + 0x0C, &miis[n][0x0C], 10)) slot = i;  // the same Mii: its id and the console that made it
            else if (empty < 0 && !(s[0x0C] | s[0x0D] | s[0x0E] | s[0x0F])) empty = i;
        }
        if (slot < 0) slot = empty;
        if (slot < 0 && n == players) slot = 99;
        if (slot < 0) continue;  // all 100 places taken, by other Miis
        u8 *s = &db[8 + slot * 0x5C];
        memcpy(s, miis[n].data(), 0x5C);
        s[0x02] = (u8)(slot / 10 | slot % 10 << 4);
        mii_places[n] = slot;
        placed++;
    }
    put_crc(0, 0xC81E);
    if (had && std::equal(before.begin(), before.end(), db.begin())) return;
    fsys::create_directories(dir);
    if (FILE *f = fopen(path.c_str(), "wb")) {
        fwrite(db.data(), 1, db.size(), f);
        fclose(f);
    }
    LOG("[fs] Mii Maker's database: %u Mii%s from this console\n", placed, placed == 1 ? "" : "s");
}

// The Play Coins, for the menu: the count alone, the rest of the file (the steps, the day) as the games left it
static std::string gamecoin_path() {
    const std::string dir = g_save_base + "/shared/extdata/00000000f000000b";
    if (!fsys::exists(dir)) create_gamecoin(dir);
    return dir + "/gamecoin.dat";
}
int play_coins() {
    u16 n = 0;
    if (FILE *f = fopen(gamecoin_path().c_str(), "rb")) {
        if (fseek(f, 4, SEEK_SET) || fread(&n, 2, 1, f) != 1) n = 0;
        fclose(f);
    }
    return le16(n);
}
bool set_play_coins(int n) {
    const u16 v = le16((u16)std::clamp(n, 0, 300));  // (a 3DS holds 300 at most)
    FILE *f = fopen(gamecoin_path().c_str(), "r+b");
    if (!f) return false;
    const bool ok = !fseek(f, 4, SEEK_SET) && fwrite(&v, 2, 1, f) == 1;
    return !fclose(f) && ok;
}

// A Mii handed out elsewhere (the player's: misc.cpp) has to name the same place as its copy in the database, so the database is
// brought up to date here if the game hasn't opened it yet: in the folder a console has from the start, as open_archive makes it.
int mii_maker_place(u32 n) {
    const std::string dir = g_save_base + "/shared/extdata/00000000f000000b";
    if (!fsys::exists(dir)) create_gamecoin(dir);
    sync_mii_db(dir);
    return n < mii_places.size() ? mii_places[n] : -1;
}

// ---- fs:USER
struct FsUser : Service {
    using Service::Service;

    u32 open_archive(u32 id, const LowPath &p, u64 *out) {
        Archive a{id, "", false};
        if (id == 3) {
            a.romfs = true;
        } else if (id == 0x2345678A) {
            u64 tid = (u64)p.word(0) | ((u64)p.word(1) << 32);
            a.dlc = (tid >> 32) == 0x0004008C;
            a.host = !a.dlc ? system_archive_path(tid) : fsys::exists(g_game.dir + "/dlc_contents.bin") ? "dlc" : "";
            if (a.host.empty()) {
                if (!a.dlc && g_missing_system_archive != tid) {  // a game without DLC asking for it is normal
                    LOG("[fs] system archive %016llx isn't there\n", (unsigned long long)tid);
                    g_missing_system_archive = tid;
                }
                return ERR_NOT_FOUND;
            }
        } else {
            a.host = archive_dir(id, p);
            if (a.host.empty()) {
                LOG("[fs] OpenArchive: unsupported archive %x path %s\n", id, p.str().c_str());
                return ERR_NOT_FOUND;
            }
            if (id == 9 || id == 10) fsys::create_directories(a.host);
            if (id == 7 && p.word(1) == 0xF000000B && !fsys::exists(a.host)) create_gamecoin(a.host);
            if (id == 7 && p.word(1) == 0xF000000B) sync_mii_db(a.host);
            if (!fsys::exists(a.host)) {
                VLOG("[fs] archive %x (%s) not formatted\n", id, a.host.c_str());
                return id == 4 ? ERR_NOT_FORMATTED : ERR_NOT_FOUND;
            }
        }
        *out = next_archive++;
        archives[*out] = a;
        VLOG("[fs] OpenArchive %x -> %llu (%s)\n", id, (unsigned long long)*out, a.host.c_str());
        g_missing_system_archive = 0;  // the game went on past a missing one it only looked for (a regional font, say): err:f mustn't blame it
        return 0;
    }

    Archive *arch(u32 lo, u32 hi) {
        auto it = archives.find((u64)lo | ((u64)hi << 32));
        return it == archives.end() ? nullptr : &it->second;
    }

    u32 open_file(Archive *a, const LowPath &p, u32 flags, ObjPtr *out) {
        if (a->id == 10 && (flags & 1)) return fs_err(700, 7, 28);
        auto fs = std::make_shared<FileSession>();
        if (a->id == 0x2345678A) {
            std::string host = a->host;
            if (a->dlc) {  // the file path: open type, content index, section (0 RomFS), ExeFS name
                char nm[24];
                snprintf(nm, sizeof nm, "dlc_%08x.romfs", p.data.size() >= 8 ? p.word(1) : 0);
                host = nm;
                fs->fd = open_part(nm, fs->base, fs->size);
                fs->part = true;
            } else {
                fs->fd = open(host.c_str(), O_RDONLY);
            }
            if (fs->fd < 0) return ERR_NOT_FOUND;
            fs->gamedata = true;
            VLOG("[fs] system archive file %s\n", host.c_str());
        } else if (a->romfs) {
            // binary path: [type, ...]; type 0 = the RomFS
            open_romfs();
            fs->romfs = true;
            fs->base = 0;
            fs->size = romfs_size + romfs_shift;
            if (p.data.size() >= 4 && p.word(0) == 2) {
                // an ExeFS file by name ("icon", "banner", "logo")
                char nm[9] = {};
                memcpy(nm, p.data.data() + 4, std::min<size_t>(8, p.data.size() - 4));
                std::string name = nm;
                if (!name.empty() && name[0] == '.') name = name.substr(1);
                fs->romfs = false;
                fs->gamedata = true;
                fs->fd = open((g_game.dir + EXEFS_PREFIX + name + ".bin").c_str(), O_RDONLY);
                VLOG("[fs] SelfNCCH ExeFS %s -> %s\n", nm, fs->fd >= 0 ? "ok" : "missing");
                if (fs->fd < 0) return ERR_NOT_FOUND;
            } else if (p.data.size() >= 4 && p.word(0) == 5) {
                // an update's own RomFS (builder/dumps.py), which the game lays over its base RomFS itself
                fs->romfs = false;
                fs->gamedata = true;
                fs->fd = open_part("update_romfs.bin", fs->base, fs->size);
                fs->part = fs->update_romfs = true;
                VLOG("[fs] SelfNCCH update RomFS -> %s\n", fs->fd >= 0 ? "ok" : "missing: the game's own");
                // Without an update, the game's own RomFS: a game that always opens its update's (a fighting game of 2014) ends on any error
                if (fs->fd < 0) {
                    fs->romfs = true;
                    fs->gamedata = fs->part = fs->update_romfs = false;
                    fs->base = 0;
                    fs->size = romfs_size + romfs_shift;
                }
            } else if (p.data.size() >= 4 && p.word(0) != 0) {
                LOG("[fs] SelfNCCH open of non-RomFS section %u\n", p.word(0));
                return ERR_NOT_FOUND;
            }
        } else {
            std::string path = a->host + sanitize(p.str());
            fs->path = path;
            int oflags = (flags & 2) ? O_RDWR : O_RDONLY;
            if (flags & 4) oflags |= O_CREAT;
            if (fsys::is_directory(path)) return fs_err(250, 7, 28);
            fs->fd = open(path.c_str(), oflags, 0644);
            if (fs->fd < 0) {
                VLOG("[fs] open %s failed\n", path.c_str());
                return fsys::exists(fsys::path(path).parent_path()) ? ERR_FILE_NOT_FOUND : ERR_PATH_NOT_FOUND;
            }
            VLOG("[fs] open %s\n", path.c_str());
#ifdef __WIIU__
            // the game's own saves are held in memory from here on (save_storage.cpp)
            if (!path.compare(0, g_save_base.size(), g_save_base) && (fs->held = wiiu::save_file_open(path, fs->fd))) {
                close(fs->fd);
                fs->fd = -1;
            }
#endif
        }
        auto ses = std::make_shared<Session>();
        ses->service = fs;
        *out = ses;
        return 0;
    }

    void handle(IPC &ipc) override {
        FsIo io(0x3000 | ipc.cmd());
        switch (ipc.cmd()) {
        case 0x0801:  // Initialize
        case 0x0861:  // InitializeWithSdkVersion
        case 0x0862:  // SetPriority
            ipc.ok();
            break;
        case 0x0863:
            ipc.ok(2);
            ipc.set(2, 0);
            break;
        case 0x080C: {  // OpenArchive(id, path type, path size, static desc, ptr)
            LowPath p = read_path(ipc[2], ipc[3], ipc[5]);
            u64 h = 0;
            u32 r = open_archive(ipc[1], p, &h);
            ipc.result(r, 3);
            ipc.set64(2, h);
            break;
        }
        case 0x080D:  // ControlArchive(archive u64, action, ...)
            if (g_verbose) LOG("[fs] control archive action %u\n", ipc[3]);
            ipc.ok();
            break;
        case 0x080E:  // CloseArchive
            archives.erase((u64)ipc[1] | ((u64)ipc[2] << 32));
            ipc.ok();
            break;
        case 0x0802: {  // OpenFile(transaction, archive u64, path type, size, flags, attrs, desc, ptr)
            Archive *a = arch(ipc[2], ipc[3]);
            if (!a) { ipc.result(ERR_ARCHIVE); break; }
            LowPath p = read_path(ipc[4], ipc[5], ipc[9]);
            ObjPtr f;
            u32 r = open_file(a, p, ipc[6], &f);
            ipc.result(r, 1, 2);
            ipc.handles(2, {f}, true);
            break;
        }
        case 0x0803: {  // OpenFileDirectly
            LowPath ap = read_path(ipc[3], ipc[4], ipc[10]);
            LowPath fp = read_path(ipc[5], ipc[6], ipc[12]);
            u64 h;
            u32 r = open_archive(ipc[2], ap, &h);
            ObjPtr f;
            if (!r) {
                r = open_file(&archives[h], fp, ipc[7], &f);
                archives.erase(h);
            }
            ipc.result(r, 1, 2);
            ipc.handles(2, {f}, true);
            break;
        }
        case 0x0804: {  // DeleteFile(transaction, archive, path type, size, desc, ptr)
            Archive *a = arch(ipc[2], ipc[3]);
            if (!a) { ipc.result(ERR_ARCHIVE); break; }
            std::string path = a->host + sanitize(read_path(ipc[4], ipc[5], ipc[7]).str());
            SAVE_SETTLE(path, true);
            ipc.result(fsys::remove(path) ? 0 : ERR_FILE_NOT_FOUND);
            save_changed(path);
            break;
        }
        case 0x0805: {  // RenameFile(transaction, src archive, src type, src size, dst archive, dst type, dst size, ...)
            Archive *a = arch(ipc[2], ipc[3]);
            Archive *b = arch(ipc[6], ipc[7]);
            if (!a || !b) { ipc.result(ERR_ARCHIVE); break; }
            std::string s = a->host + sanitize(read_path(ipc[4], ipc[5], ipc[11]).str());
            std::string d = b->host + sanitize(read_path(ipc[8], ipc[9], ipc[13]).str());
            SAVE_SETTLE(s, true);
            SAVE_SETTLE(d, true);
            std::error_code ec;
            fsys::rename(s, d, ec);
            ipc.result(ec ? ERR_FILE_NOT_FOUND : 0);
            save_changed(d);
            break;
        }
        case 0x0806:    // DeleteDirectory
        case 0x0807: {  // DeleteDirectoryRecursively
            Archive *a = arch(ipc[2], ipc[3]);
            if (!a) { ipc.result(ERR_ARCHIVE); break; }
            std::string path = a->host + sanitize(read_path(ipc[4], ipc[5], ipc[7]).str());
            SAVE_SETTLE(path, true);
            std::error_code ec;
            if (ipc.cmd() == 0x0807) fsys::remove_all(path, ec);
            else fsys::remove(path, ec);
            ipc.result(ec ? ERR_PATH_NOT_FOUND : 0);
            save_changed(path);
            break;
        }
        case 0x0808: {  // CreateFile(transaction, archive, path type, size, attrs, filesize u64, desc, ptr)
            Archive *a = arch(ipc[2], ipc[3]);
            if (!a) { ipc.result(ERR_ARCHIVE); break; }
            std::string path = a->host + sanitize(read_path(ipc[4], ipc[5], ipc[10]).str());
            u64 size = (u64)ipc[7] | ((u64)ipc[8] << 32);
            if (fsys::exists(path)) { ipc.result(ERR_FILE_EXISTS); break; }
            if (!fsys::exists(fsys::path(path).parent_path())) { ipc.result(ERR_PATH_NOT_FOUND); break; }
            int fd = open(path.c_str(), O_CREAT | O_RDWR, 0644);
            if (fd >= 0) {
                save_resize(fd, size);
                close(fd);
            }
            VLOG("[fs] CreateFile %s size %llx\n", path.c_str(), (unsigned long long)size);
            save_changed(path);
            ipc.result(fd >= 0 ? 0 : ERR_PATH_NOT_FOUND);
            break;
        }
        case 0x0809: {  // CreateDirectory(transaction, archive, type, size, attrs, desc, ptr)
            Archive *a = arch(ipc[2], ipc[3]);
            if (!a) { ipc.result(ERR_ARCHIVE); break; }
            std::string path = a->host + sanitize(read_path(ipc[4], ipc[5], ipc[8]).str());
            if (fsys::exists(path)) { ipc.result(ERR_DIR_EXISTS); break; }
            std::error_code ec;
            fsys::create_directory(path, ec);
            ipc.result(ec ? ERR_PATH_NOT_FOUND : 0);
            save_changed(path);
            break;
        }
        case 0x080A: {  // RenameDirectory
            Archive *a = arch(ipc[2], ipc[3]);
            Archive *b = arch(ipc[6], ipc[7]);
            if (!a || !b) { ipc.result(ERR_ARCHIVE); break; }
            std::string s = a->host + sanitize(read_path(ipc[4], ipc[5], ipc[11]).str());
            std::string d = b->host + sanitize(read_path(ipc[8], ipc[9], ipc[13]).str());
            SAVE_SETTLE(s, true);
            SAVE_SETTLE(d, true);
            std::error_code ec;
            fsys::rename(s, d, ec);
            ipc.result(ec ? ERR_PATH_NOT_FOUND : 0);
            save_changed(d);
            break;
        }
        case 0x080B: {  // OpenDirectory(archive u64, type, size, desc, ptr)
            Archive *a = arch(ipc[1], ipc[2]);
            if (!a || a->romfs) { ipc.result(ERR_ARCHIVE); break; }
            if (a->id == 10) { ipc.result(ERR_UNSUPPORTED, 1, 2); ipc.handles(2, {nullptr}, true); break; }
            std::string path = a->host + sanitize(read_path(ipc[3], ipc[4], ipc[6]).str());
            if (!fsys::is_directory(path)) { VLOG("[fs] OpenDirectory %s: not found\n", path.c_str()); ipc.result(ERR_PATH_NOT_FOUND, 1, 2); ipc.handles(2, {nullptr}, true); break; }
            SAVE_SETTLE(path, false);  // the sizes it lists come from storage
            auto ds = std::make_shared<DirSession>();
            for (auto &e : fsys::directory_iterator(path)) ds->entries.push_back(e);
            VLOG("[fs] OpenDirectory %s: %zu entries\n", path.c_str(), ds->entries.size());
            auto ses = std::make_shared<Session>();
            ses->service = ds;
            ipc.ok(1, 2);
            ipc.handles(2, {ses}, true);
            break;
        }
        case 0x080F:    // FormatThisUserSaveData
        case 0x084C: {  // FormatSaveData
            std::string d = save_data_root() + "/savedata";
            std::error_code ec;
            // size in 512-byte blocks, directories, files, two bucket counts, duplicate data: after the archive's path in FormatSaveData
            const int at = ipc.cmd() == 0x084C ? 4 : 1;
            FS_NOTE("save: formatting");
            SAVE_SETTLE(d, true);
            fsys::remove_all(d, ec);
            fsys::create_directories(d);
            keep_format_info(d, {ipc[at] * 512, ipc[at + 1], ipc[at + 2], ipc[at + 5] & 0xff});
            FS_NOTE("save: formatted");
            LOG("[fs] formatted save data at %s\n", d.c_str());
            save_changed(d);
            ipc.ok();
            save_made_delay(ipc);
            break;
        }
        case 0x0845: {  // GetFormatInfo(archive id, path type, size, desc, ptr)
            std::string d = archive_dir(ipc[1], read_path(ipc[2], ipc[3], ipc[5]));
            if (d.empty() || !fsys::exists(d)) {
                ipc.result(ERR_NOT_FORMATTED, 5);
                break;
            }
            const FormatInfo info = format_info(d);
            ipc.ok(5);
            ipc.set(2, info.bytes);
            ipc.set(3, info.dirs);
            ipc.set(4, info.files);
            ipc.set(5, info.duplicate);
            break;
        }
        case 0x0851:    // CreateExtSaveData(info: media type, save id u64, unknown; directories, files, size limit u64, icon size, [icon])
        case 0x0852:    // DeleteExtSaveData(info)
        // The forms before system version 5, with the counts in the same places. Unanswered, a game of 2012 was told its extra data was made
        // and asked to make it again at every start (2026-12-20).
        case 0x0830:    // CreateExtSaveData(media type, save id u64, icon size, directories, files, [icon])
        case 0x0835: {  // DeleteExtSaveData(media type, save id's low word)
            char b[64];
            snprintf(b, sizeof b, "/extdata/%08x%08x", ipc.cmd() == 0x0835 ? 0 : ipc[3], ipc[2]);
            const std::string d = save_data_root() + b;
            if (ipc.cmd() == 0x0852 || ipc.cmd() == 0x0835) {  // what a game does before it makes its extra data anew ("initialize")
                std::error_code ec;
                SAVE_SETTLE(d, true);
                fsys::remove_all(d, ec);
                fsys::remove(d + ".format", ec);
            } else {
                // The counts are asked back (GetFormatInfo), with no size, as for a save: answered with a save's defaults, game P
                // called its extra data corrupted at every start after the first (2026-11-13).
                fsys::create_directories(d);
                keep_format_info(d, {0, ipc[5], ipc[6], 0});
            }
            save_changed(d);
            ipc.ok();
            save_made_delay(ipc);
            break;
        }
        case 0x0812:  // GetFreeBytes
            ipc.ok(3);
            ipc.set64(2, 0x10000000ull);
            break;
        case 0x0813:  // GetCardType
            ipc.ok(2);
            ipc.set(2, 0);
            break;
        case 0x0814:    // GetSdmcArchiveResource
        case 0x0815:    // GetNandArchiveResource
        case 0x0849: {  // GetArchiveResource
            ipc.ok(5);
            ipc.set(2, 0x200);      // sector size
            ipc.set(3, 0x20000);    // cluster size
            ipc.set(4, 0x80000);    // partition capacity in clusters
            ipc.set(5, 0x80000);    // free clusters
            break;
        }
        case 0x0817:  // IsSdmcDetected
        case 0x0818:  // IsSdmcWritable
        case 0x0821:  // CardSlotIsInserted
            ipc.ok(2);
            ipc.set(2, 1);
            break;
        case 0x082E:  // GetProductInfo(process id)
            ipc.ok(6);
            memset(gptr(ipc.buf + 8), 0, 16);
            break;
        case 0x082F:  // GetProgramLaunchInfo
            ipc.ok(5);
            ipc.set64(2, g_game.program_id);
            ipc.set(4, 2);  // game card
            ipc.set(5, 0);
            break;
        case 0x086E:  // SetThisSaveDataSecureValue
        case 0x0867:  // ControlSecureSave
            ipc.ok();
            break;
        case 0x086F:  // GetThisSaveDataSecureValue
            ipc.ok(5);
            ipc.set(2, 0);  // exists
            ipc.set(3, 0);
            ipc.set64(4, 0);
            break;
        default:
            unimplemented(ipc);
        }
    }
};

void register_fs() { register_service(std::make_shared<FsUser>("fs:USER")); }

}  // namespace kernel
