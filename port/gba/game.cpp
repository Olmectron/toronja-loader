// A game being played (game.h)
#include "game.h"
#include "archive.h"
#include "cable.h"
#include "names.h"

#include <ctype.h>
#include <dirent.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <map>

namespace gbx {

std::vector<u8> file_read(const std::string &path, size_t most) {
    std::vector<u8> v;
    FILE *f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
    if (!f) return v;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n > 0) {
        v.resize(std::min((size_t)n, most));
        if (fread(v.data(), 1, v.size(), f) != v.size()) v.clear();
    }
    fclose(f);
    return v;
}
bool file_write(const std::string &path, const std::vector<std::pair<const void *, size_t>> &parts) {
    const std::string part = path + ".new";
    FILE *f = fopen(part.c_str(), "wb");
    if (!f) return false;
    bool ok = true;
    for (const auto &[p, n] : parts) ok = ok && fwrite(p, 1, n, f) == n;
    ok = fclose(f) == 0 && ok;
    if (!ok) return unlink(part.c_str()), false;
    unlink(path.c_str());  // (the card's file system renames over nothing)
    return rename(part.c_str(), path.c_str()) == 0;
}

static s64 local_seconds() {
    const time_t t = time(nullptr);
    struct tm m;
    localtime_r(&t, &m);
    // days since 1970 of a date
    const int y = m.tm_year + 1900 - (m.tm_mon < 2), era = y / 400, yoe = y - era * 400;
    const int doy = (153 * (m.tm_mon + (m.tm_mon > 1 ? -2 : 10)) + 2) / 5 + m.tm_mday - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return ((s64)era * 146097 + doe - 719468) * 86400 + m.tm_hour * 3600 + m.tm_min * 60 + m.tm_sec;
}

bool Game::is_rom(const std::string &f) { return rom_name(f); }
std::string Game::short_name(const std::string &path) { return gbx::short_name(path); }
void Game::files(const std::string &path, const std::string &base) {
    rom_path = path, name = short_name(path);
    const std::string image = is_archive(path) ? archive_name(path) : path;
    advance = !image.empty() && tolower((unsigned char)image.back()) == 'a';  // (.gba; open() looks at the image itself)
    const char *const kind = advance ? "gba" : "gb";
    for (const std::string &d : {base, base + "/saves", base + "/saves/" + kind, base + "/gba", base + "/gba/" + name}) mkdir(d.c_str(), 0777);
    dir = base + "/gba/" + name, save_path = base + "/saves/" + kind + "/" + name + ".sav";
}

void Game::files_none(const std::string &base) {
    rom_path.clear(), name = "no-cartridge", advance = true;
    for (const std::string &d : {base, base + "/gba", base + "/gba/" + name}) mkdir(d.c_str(), 0777);
    dir = base + "/gba/" + name, save_path.clear();
}

Cartridge::~Cartridge() { free(p); }
u32 crc_more(u32 crc, const u8 *p, size_t n) {
    static u32 t[256];
    if (!t[1])
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xedb88320u : c >> 1;
            t[i] = c;
        }
    u32 c = ~crc;
    while (n--) c = c >> 8 ^ t[(c ^ *p++) & 255];
    return ~c;
}
std::shared_ptr<Cartridge> cartridge_room(u32 n) {
    auto c = std::make_shared<Cartridge>();
    const size_t room = ((size_t)n + 8191) & ~(size_t)4095;
    c->p = (u8 *)memalign(4096, room);
    if (!c->p) return nullptr;
    memset(c->p + n, 0, room - n);
    c->size = n;
    return c;
}
static void name_it(Cartridge &c, u32 crc, const std::string &path) {
    c.path = path, c.crc = crc;
    c.advance = c.p[0xb2] == 0x96 && ld<u32>(c.p + 0x104) != 0x6666edce;
    c.id = ld<u32>(c.p + (c.advance ? 0xac : 0x14c)) ^ ld<u32>(c.p + (c.advance ? 0xbc : 0x134)) ^ c.size;
}
bool cartridge_filled(Cartridge &c, u32 crc, u32 wanted, const std::string &path) {
    if (crc != wanted) return false;
    return name_it(c, crc, path), true;
}
std::shared_ptr<Cartridge> cartridge_open(const std::string &path, std::string *err) {
    std::vector<u8> v;
    if (!is_archive(path)) v = file_read(path);
    else if (!archive_read(path, v, err)) return nullptr;
    if (v.size() < 0x150 || v.size() > (32u << 20)) return *err = v.empty() ? "The file can't be read." : "This isn't a game's image.", nullptr;
    auto c = cartridge_room((u32)v.size());
    if (!c) return *err = "There isn't enough memory.", nullptr;
    memcpy(c->p, v.data(), v.size());
    name_it(*c, crc_more(0, c->p, c->size), path);
    return c;
}
std::shared_ptr<Cartridge> cartridge_none() {
    auto c = cartridge_room(1024);
    if (c) memset(c->p, 0, 1024), c->advance = true, c->id = 0x656e6f6e;
    return c;
}

static void roms_in(const std::string &folder, int depth, std::vector<std::string> &out) {
    DIR *dp = opendir(folder.c_str());
    if (!dp) return;
    while (const dirent *e = readdir(dp)) {
        if (e->d_name[0] == '.') continue;
        const std::string p = folder + "/" + e->d_name;
        if (e->d_type == DT_DIR) {
            if (depth) roms_in(p, depth - 1, out);
        } else if (Game::is_rom(e->d_name) || is_archive(e->d_name)) {
            out.push_back(p);
        }
    }
    closedir(dp);
}
std::shared_ptr<Cartridge> cartridge_find(const std::string &base, u32 crc, u32 size, const std::string &path, double most) {
    using Clock = std::chrono::steady_clock;
    const auto from = Clock::now();
    const std::string root = base.substr(0, base.find_last_of('/') + 1), wanted = Game::short_name(path);
    std::vector<std::string> all;
    for (const char *d : {"roms/gba", "roms/gbc", "roms/gb", "gba", "gbc", "gb"}) roms_in(root + d, 2, all);
    roms_in(base + "/roms", 2, all), roms_in(root + "roms", 0, all);
    // the ones of that name first, then the plain files of that size, then archives whose names begin alike
    const auto late = [&] { return std::chrono::duration<double>(Clock::now() - from).count() > most; };
    for (int pass = 0; pass < 3 && !(pass && late()); pass++) {
        std::vector<std::string> order;
        for (const std::string &p : all) {
            if (pass && late()) break;
            const std::string name = Game::short_name(p);
            struct stat st;
            if (pass == 0 ? name != wanted : name == wanted) continue;
            if (pass == 1 && (is_archive(p) || stat(p.c_str(), &st) || (u64)st.st_size != size)) continue;
            if (pass == 2 && (!is_archive(p) || name.compare(0, 8, wanted, 0, 8) || order.size() > 12)) continue;
            order.push_back(p);
        }
        for (const std::string &p : order) {
            std::string err;
            std::shared_ptr<Cartridge> c = cartridge_open(p, &err);
            if (c && c->crc == crc && c->size == size) return c;
            if (late()) break;
        }
    }
    log("[game] no file with the sum %08x among %u\n", crc, (u32)all.size());
    return nullptr;
}

bool Machine::start(std::shared_ptr<Cartridge> c, const std::vector<u8> &save, bool translate, const std::string &learned, std::string *err) {
    stop();
    cart = c;
    if (cart->advance) {
        a = std::make_unique<Gba>();
        a->wall_clock = local_seconds;
        const bool none = cart->size == 1024;
        const u16 waits = none ? 0x4317 : gba_probe_waits(cart->p, cart->size);
        log("[game] the cartridge's speed (WAITCNT): %04x\n", waits);
        gba_init(*a, cart->p, cart->size, waits);
        gba_save_set(*a, save);
        if (none) gba_wait_for_program(*a);
        if (translate) rec_gba_open(*a, learned);
        return true;
    }
    b = std::make_unique<Gb>();
    b->wall_clock = [] { return (s64)time(nullptr); };  // (it only counts what goes by; other programs keep it in the save as this)
    if (!gb_init(*b, cart->p, cart->size)) return b.reset(), *err = "The cartridge is of a kind that isn't known yet.", false;
    gb_save_set(*b, save);
    if (translate) rec_gb_open(*b, learned);
    return true;
}
void Machine::widen(int w, int h) {
    if (w ? wide && wide->w == w && wide->h == h : !wide) return;
    wide.reset();
    if (w) wide = a ? std::make_unique<Wide>(240, 160, w, h) : std::make_unique<Wide>(160, 144, w, h);
    if (a) a->wide = wide.get();
    else if (b) b->wide = wide.get();
}

void Machine::stop() {
    wide.reset();
    if (a) rec_gba_close(*a), a.reset();
    if (b) rec_gb_close(*b), b.reset();
    cart.reset();
}

bool Game::open(std::string *err, bool translate) {
    const std::shared_ptr<Cartridge> c = rom_path.empty() ? cartridge_none() : cartridge_open(rom_path, err);
    if (!c) return false;
    advance = c->advance;
    std::vector<u8> sv = file_read(save_path);
    if (sv.empty() && !rom_path.empty()) {  // one another program left beside the game
        sv = file_read(rom_path.substr(0, rom_path.rfind('.')) + ".sav", 0x20000 + 64);
        if (!sv.empty()) log("[game] the save beside the game is taken as the first one\n");
    }
    if (!start(c, sv, translate, rom_path.empty() ? "" : dir + "/learned.bin", err)) return false;
    w = advance ? 240 : 160, h = advance ? 160 : 144;
    color = b && b->cgb;
    exact = false;
    struct stat st;
    local_play = stat((dir + "/network.txt").c_str(), &st) == 0 ? 2 : -1;  // (that file: as the first versions kept it)
    if (FILE *f = fopen((dir + "/local_play.txt").c_str(), "r")) {
        if (int v; fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 2) local_play = v;
        fclose(f);
    }
    if (advance && !rom_path.empty()) {
        exact = stat((dir + "/exact.txt").c_str(), &st) == 0;
        if (exact) log("[game] simulating the console: interpreted, a cycle at a time\n");
        gba_exact(*a, exact);
    }
    return true;
}
void Game::close() {
    if (!a && !b) return;
    flush(true);
    // (for the list's icon: not a fade's or an empty screen, which says nothing of the game: the one there was stays)
    const u32 size[2] = {(u32)w, (u32)h}, *const px = picture();
    std::map<u32, int> seen;
    int most = 0;
    for (int i = 0; i < w * h; i += 7) most = std::max(most, ++seen[px[i] & 0xffffff]);
    if (most < w * h / 7 * 97 / 100) file_write(dir + "/last.bin", {{size, sizeof size}, {px, (size_t)w * h * 4}});
    stats();
    stop();
}
void Game::reset() {
    flush(true);
    const std::vector<u8> sv = advance ? gba_save_get(*a) : gb_save_get(*b);
    if (advance) {
        gba_reset(*a), gba_save_set(*a, sv);
        if (rom_path.empty()) gba_wait_for_program(*a);
        gba_mapped(*a);
    } else {
        gb_reset(*b), gb_save_set(*b, sv), gb_mapped(*b);
    }
}
static void keep(const std::string &path, bool on, const char *text) {  // an option of one game: its file is there, or isn't
    if (on) file_write(path, {{text, strlen(text)}});
    else unlink(path.c_str());
}
void Game::play_by(int how) {
    local_play = how;
    if (how < 0) return void((unlink((dir + "/local_play.txt").c_str()), unlink((dir + "/network.txt").c_str())));
    const std::string t = std::to_string(how) + "\nThis game's link cable to other consoles: 0 off, 1 local wireless (LDN), 2 local network.\n";
    if (file_write(dir + "/local_play.txt", {{t.data(), t.size()}})) unlink((dir + "/network.txt").c_str());
}
void Game::simulate(bool on) {
    if (!a || on == exact) return;
    exact = on;
    gba_exact(*a, on);
    log("[game] simulating the console: %s\n", on ? "on" : "off");
    keep(dir + "/exact.txt", on, "This game runs with \"Simulate a real GBA\". Without this file it doesn't.\n");
}
void Game::stats() { advance ? rec_gba_stats(*a) : rec_gb_stats(*b); }

void Game::frame(u32 keys, bool skip) {
    if (advance) a->skip_picture = skip, gba_keys(*a, keys), gba_frame(*a);
    else b->skip_picture = skip, gb_keys(*b, keys & 0xff), gb_frame(*b);
}

const char *const shade_names[k_shades] = {"Grey", "Green", "Light green", "Brown", "Blue", "Night", "Red and blue"};
void Game::colours(int how, int shades) {
    if (advance) return ppu_colours(*a, how);
    gb_palettes(*b, how);
    static const u32 k[k_shades][3][4] = {
        {{0xffffff, 0xaaaaaa, 0x555555, 0x000000}, {0xffffff, 0xaaaaaa, 0x555555, 0x000000}, {0xffffff, 0xaaaaaa, 0x555555, 0x000000}},
        {{0x9cb01a, 0x82981c, 0x33602c, 0x10350f}, {0x9cb01a, 0x82981c, 0x33602c, 0x10350f}, {0x9cb01a, 0x82981c, 0x33602c, 0x10350f}},
        {{0xe2f4cc, 0x9fc77f, 0x4a7a56, 0x12242a}, {0xe2f4cc, 0x9fc77f, 0x4a7a56, 0x12242a}, {0xe2f4cc, 0x9fc77f, 0x4a7a56, 0x12242a}},
        {{0xfbf0dc, 0xd8b284, 0x8a5b36, 0x2e1a0e}, {0xfbf0dc, 0xd8b284, 0x8a5b36, 0x2e1a0e}, {0xfbf0dc, 0xd8b284, 0x8a5b36, 0x2e1a0e}},
        {{0xf0f8ff, 0x94bfe8, 0x3a66a8, 0x0c1838}, {0xf0f8ff, 0x94bfe8, 0x3a66a8, 0x0c1838}, {0xf0f8ff, 0x94bfe8, 0x3a66a8, 0x0c1838}},
        {{0x0c0e14, 0x3c4456, 0x8c98ac, 0xe8ecf4}, {0x0c0e14, 0x3c4456, 0x8c98ac, 0xe8ecf4}, {0x0c0e14, 0x3c4456, 0x8c98ac, 0xe8ecf4}},
        {{0xffffff, 0xb0b0b0, 0x606060, 0x101010}, {0xffffff, 0xf09080, 0xa83838, 0x301010}, {0xffffff, 0x80b0f0, 0x3858a8, 0x101030}},
    };
    for (int i = 0; i < 12; i++) {
        const u32 c = k[std::clamp(shades, 0, k_shades - 1)][i / 4][i % 4];
        b->shades[i] = c >> 16 | (c & 0xff00) | (c & 0xff) << 16 | 0xff000000u;
    }
}

// ---------------------------------------------------------------- saved states: the machine's memory as it is, then (a mark, its size and) the picture
namespace {
struct Head {
    char magic[4];
    u32 version, size, id;
};
constexpr u32 k_version = 1, k_pic_mark = 0x50584247;
Head head_of(const Cartridge &c) { return {{'G', 'B', 'X', c.advance ? 'A' : 'B'}, k_version, (u32)(c.advance ? sizeof(GbaState) : sizeof(GbState)), c.id}; }
}  // namespace

std::vector<u8> Machine::state() const {
    const Head hd = head_of(*cart);
    const bool bus = a && a->exact;  // (what the bus was doing)
    std::vector<u8> v(sizeof hd + hd.size + (bus ? sizeof(GbaExact) : 0));
    memcpy(v.data(), &hd, sizeof hd);
    memcpy(v.data() + sizeof hd, a ? (const void *)&a->s : (const void *)&b->s, hd.size);
    if (bus) memcpy(v.data() + sizeof hd + hd.size, &a->x, sizeof a->x);
    // (where the translated code finds things is of this run of the program, not of the machine)
    u8 *const s = v.data() + sizeof hd;
    if (a) memset(s + offsetof(GbaState, c) + offsetof(ArmCpu, link), 0, sizeof(ArmCpu) - offsetof(ArmCpu, link));
    else memset(s + offsetof(GbState, c) + offsetof(GbCpu, raw), 0, sizeof(GbCpu) - offsetof(GbCpu, raw));
    return v;
}
bool Machine::set_state(const std::vector<u8> &v, bool linked) {
    Head hd;
    const Head want = head_of(*cart);
    if (v.size() < sizeof hd) return false;
    memcpy(&hd, v.data(), sizeof hd);
    const size_t least = a ? offsetof(GbaState, link_kind) : offsetof(GbState, link_in);  // (one from before the link is shorter)
    if (memcmp(&hd.magic, &want.magic, 8) || hd.id != want.id || hd.size > want.size || hd.size < least || v.size() < sizeof hd + hd.size) return false;
    const u8 *const s = v.data() + sizeof hd;
    if (a) {
        const ArmCpu was = a->s.c;
        memset((void *)&a->s, 0, sizeof a->s), memcpy((void *)&a->s, s, hd.size);
        memcpy(a->s.c.host, was.host, sizeof was.host), a->s.c.link = 0;
        const bool exact = a->exact;
        a->exact = v.size() >= sizeof hd + hd.size + sizeof(GbaExact) && ld<u32>(s + hd.size) != k_pic_mark;
        if (a->exact) memcpy((void *)&a->x, s + hd.size, sizeof a->x);
        gba_mapped(*a);
        gba_exact(*a, exact);  // (a state of the other way is taken too)
        if (!linked) a->s.link_kind = 0, a->s.clock_base = 0;
    } else {
        const GbCpu was = b->s.c;
        memset((void *)&b->s, 0, sizeof b->s), memcpy((void *)&b->s, s, hd.size);
        memcpy(b->s.c.host, was.host, sizeof was.host);
        gb_mapped(*b);
        if (!linked) b->s.clock_base = 0;
    }
    return true;
}
u64 Machine::sum() const {
    u64 h = 0xcbf29ce484222325ull;
    auto add = [&](const void *p, size_t n) {
        const u8 *q = (const u8 *)p;
        for (; n >= 8; n -= 8, q += 8) h = (h ^ ld<u64>(q)) * 0x9e3779b97f4a7c15ull, h ^= h >> 32;
    };
    if (a) {
        const u64 now = gba_now(*a);
        add(a->s.c.r, 64), add(&now, 8), add(a->s.iwram, sizeof a->s.iwram), add(a->s.ewram, sizeof a->s.ewram), add(a->s.save, a->s.save_kind ? 0x2000 : 0);
    } else {
        const u64 now = gb_now(*b), pc = b->s.c.pc | (u64)b->s.c.sp << 32;
        add(&pc, 8), add(&now, 8), add(b->s.hram, sizeof b->s.hram), add(b->s.wram, sizeof b->s.wram), add(b->s.ram, 0x2000);
    }
    return h;
}

bool Game::state_there(int slot) const { return state_time(slot) != 0; }
s64 Game::state_time(int slot) const {
    struct stat st;
    return stat(state_path(slot).c_str(), &st) == 0 ? std::max<s64>(st.st_mtime, 1) : 0;
}
bool Game::state_save(int slot) {
    const std::vector<u8> v = state();
    const u32 mark[2] = {k_pic_mark, (u32)w | (u32)h << 16};
    const bool ok = file_write(state_path(slot), {{v.data(), v.size()}, {mark, sizeof mark}, {picture(), (size_t)w * h * 4}});
    log("[state] %d %s\n", slot, ok ? "saved" : "couldn't be written");
    return ok;
}
std::vector<u32> Game::state_picture(int slot) const {
    std::vector<u32> px;
    FILE *f = fopen(state_path(slot).c_str(), "rb");
    if (!f) return px;
    const size_t n = (size_t)w * h;
    u32 mark[2] = {};
    px.resize(n);
    if (fseek(f, -(long)(n * 4 + 8), SEEK_END) || fread(mark, 4, 2, f) != 2 || mark[0] != k_pic_mark || mark[1] != ((u32)w | (u32)h << 16) || fread(px.data(), 4, n, f) != n)
        px.clear();
    fclose(f);
    return px;
}
bool Game::state_load(int slot) {
    const std::vector<u8> v = file_read(state_path(slot)), was = slot == k_undo ? std::vector<u8>() : state();
    if (!set_state(v)) return log("[state] %d isn't of this game and version\n", slot), false;
    if (!was.empty()) file_write(state_path(k_undo), {{was.data(), was.size()}});
    if (a) a->save_dirty = true, a->save_quiet = 0;
    else b->save_dirty = true, b->save_quiet = 0;
    log("[state] %d loaded\n", slot);
    return true;
}

void Game::flush(bool now) {
    if (!a && !b) return;
    bool &dirty = advance ? a->save_dirty : b->save_dirty;
    if (!dirty || save_path.empty() || (!now && (advance ? a->save_quiet : b->save_quiet) < 40)) return;
    dirty = false;
    const std::vector<u8> v = advance ? gba_save_get(*a) : gb_save_get(*b);
    if (v.empty() || (b && !b->battery)) return;
    if (!file_write(save_path, {{v.data(), v.size()}})) log("[game] the save couldn't be written\n"), dirty = true, (advance ? a->save_quiet : b->save_quiet) = 0;
}

}  // namespace gbx
