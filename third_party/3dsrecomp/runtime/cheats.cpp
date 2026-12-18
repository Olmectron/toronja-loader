// Cheat codes (cheats.h): the ones 3DS cheat files have, Gateway's (Action Replay's) lines of two numbers, done once a VBlank on the
// game's memory, and a search of that memory to find where a value is.
//
// The file is Citra's and Luma's: a name between brackets, then its lines, "XXXXXXXX YYYYYYYY". Lines that begin with * or # are notes.
// A code that writes to the game's own instructions does nothing here: they were compiled into this program (problem() says so). One that
// writes a number with decimals they load works (loader.h's code_number).
#include "cheats.h"

#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>

#include "kernel.h"
#include "loader.h"
#include "rt.h"

namespace cheats {
namespace {
struct Line {
    u32 a, b;
};
struct Cheat {
    std::string name;
    std::vector<Line> lines;
    bool on = false, bad = false, code = false;
};
struct Hold {
    Type type;
    u32 addr, bits;
};
std::mutex m;  // the lists: the menu's thread changes them, the VBlank's reads them
std::vector<Cheat> list;
std::vector<Hold> holds;
std::string codes_path, state_path;
std::atomic<bool> all_on{true};
std::vector<std::pair<u32, u32>> ranges;  // what a code may write (first address, one past the last), sorted
u64 ranges_at;

constexpr size_t k_most_steps = 200000;  // lines a cheat may run in one VBlank (a loop that never ends stops there)

void refresh_ranges(bool now) {  // (kernel's lock is taken: not at every VBlank)
    if (!now && !ranges.empty() && g_frame < ranges_at + 30) return;
    ranges_at = g_frame;
    ranges = kernel::writable_ranges();
    ranges.insert(ranges.begin(), {g_game.text_addr, g_game.text_addr + g_game.text_size});  // (its numbers: see the top)
}
bool can(u32 addr, u32 size) {
    for (auto &r : ranges)
        if (addr >= r.first && addr < r.second) return r.second - addr >= size;
    return false;
}
bool in_code(u32 addr) { return addr >= g_game.text_addr && addr < g_game.text_addr + g_game.text_size; }

// one cheat, once. The rules are the Action Replay's, as Citra has them for Gateway's codes
void run(const Cheat &ch, u32 buttons) {
    const std::vector<Line> &l = ch.lines;
    u32 offset = 0, reg = 0, loop_count = 0;
    size_t loop_at = 0, steps = 0;
    bool looping = false;
    int skipping = 0;  // how many conditions deep, from the first that failed
    auto rd = [&](u32 a, u32 size) -> u32 {
        if (!can(a, size) && !(a >= g_game.ro_addr && a < g_game.data_addr + g_game.data_size)) return 0;
        return size == 4 ? r32(a) : size == 2 ? r16(a) : r8(a);
    };
    auto wr = [&](u32 a, u32 size, u32 v) {
        if (!can(a, size)) return;
        if (size == 4) w32(a, v);
        else if (size == 2) w16(a, (u16)v);
        else w8(a, (u8)v);
    };
    for (size_t i = 0; i < l.size() && steps < k_most_steps; i++, steps++) {
        const u32 op = l[i].a >> 28, x = l[i].a & 0x0FFFFFFFu, y = l[i].b, sub = l[i].a >> 24;
        if (skipping) {  // only what opens and closes conditions counts, and a code's end
            if (op >= 3 && op <= 0xA) skipping++;
            else if (sub == 0xDD) skipping++;
            else if (sub == 0xD0) skipping--;
            else if (sub == 0xD2) skipping = 0, offset = reg = 0, looping = false;
            else if (op == 0xE) i += (y + 7) / 8;  // (its data is not lines)
            else if (sub == 0xD1 && looping) {
                skipping = 0;
                if (loop_count) loop_count--, i = loop_at;
                else looping = false;
            }
            continue;
        }
        const u32 at = x + offset;
        bool holds_true = true, condition = false;
        auto half = [&] { return rd(at, 2) & ~(y >> 16) & 0xFFFF; };
        switch (op) {
        case 0x0: wr(at, 4, y); break;
        case 0x1: wr(at, 2, y & 0xFFFF); break;
        case 0x2: wr(at, 1, y & 0xFF); break;
        case 0x3: condition = true, holds_true = y > rd(at, 4); break;
        case 0x4: condition = true, holds_true = y < rd(at, 4); break;
        case 0x5: condition = true, holds_true = y == rd(at, 4); break;
        case 0x6: condition = true, holds_true = y != rd(at, 4); break;
        case 0x7: condition = true, holds_true = (y & 0xFFFF) > half(); break;
        case 0x8: condition = true, holds_true = (y & 0xFFFF) < half(); break;
        case 0x9: condition = true, holds_true = (y & 0xFFFF) == half(); break;
        case 0xA: condition = true, holds_true = (y & 0xFFFF) != half(); break;
        case 0xB: offset = rd(at, 4); break;
        case 0xC: looping = true, loop_count = y, loop_at = i; break;
        case 0xD:
            switch (sub) {
            case 0xD0: break;  // the end of a condition that held
            case 0xD1:
                if (looping) {
                    if (loop_count) loop_count--, i = loop_at;
                    else looping = false;
                }
                break;
            case 0xD2: offset = reg = 0, looping = false; break;
            case 0xD3: offset = y; break;
            case 0xD4: reg += y; break;
            case 0xD5: reg = y; break;
            case 0xD6: wr(y + offset, 4, reg), offset += 4; break;
            case 0xD7: wr(y + offset, 2, reg & 0xFFFF), offset += 2; break;
            case 0xD8: wr(y + offset, 1, reg & 0xFF), offset += 1; break;
            case 0xD9: reg = rd(y + offset, 4); break;
            case 0xDA: reg = rd(y + offset, 2); break;
            case 0xDB: reg = rd(y + offset, 1); break;
            case 0xDC: offset += y; break;
            case 0xDD: condition = true, holds_true = (buttons & y) == y; break;
            }
            break;
        case 0xE: {  // the bytes in the lines that follow, y of them
            for (u32 k = 0; k < y && i + 1 + k / 8 < l.size(); k++) {
                const Line &d = l[i + 1 + k / 8];
                const u32 w = k & 4 ? d.b : d.a;
                wr(at + k, 1, w >> (k & 3) * 8 & 0xFF);
            }
            i += ((size_t)y + 7) / 8;
            break;
        }
        case 0xF:  // y bytes from the offset to x
            for (u32 k = 0; k < y && k < 0x100000u; k++) wr(x + k, 1, rd(offset + k, 1));
            break;
        }
        if (condition && !holds_true) skipping = 1;
    }
}

std::string trimmed(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}

// What a file says. A name alone, with no lines (a heading), is left out
void read_codes(const std::string &text) {
    std::vector<Cheat> out;
    Cheat cur;
    bool any = false;
    auto end = [&] {
        if (any && !cur.lines.empty()) out.push_back(cur);
        cur = Cheat{}, any = false;
    };
    for (size_t pos = 0; pos < text.size();) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        const std::string s = trimmed(text.substr(pos, e - pos));
        pos = e + 1;
        if (s.empty() || s[0] == '*' || s[0] == '#') continue;
        if (s[0] == '[') {
            end();
            const size_t close = s.rfind(']');
            cur.name = trimmed(s.substr(1, close == std::string::npos || close < 1 ? std::string::npos : close - 1));
            any = true;
            continue;
        }
        if (!any) continue;  // (before the first name)
        Line ln{};
        int used = 0;
        if (sscanf(s.c_str(), "%8x%*[ \t]%8x%n", &ln.a, &ln.b, &used) == 2 && used == 17) cur.lines.push_back(ln);
        else if (s[0] != '/' && s[0] != '{') cur.bad = true;
    }
    end();
    for (Cheat &c : out) {  // does it write to instructions? (an address of the line's own, with no pointer before it)
        bool pointer = false;
        for (size_t i = 0; i < c.lines.size(); i++) {
            const u32 op = c.lines[i].a >> 28, sub = c.lines[i].a >> 24, x = c.lines[i].a & 0x0FFFFFFFu;
            if (op == 0xB || sub == 0xD3 || sub == 0xDC) pointer = true;
            if (sub == 0xD2) pointer = false;
            if (!pointer && (op <= 2 || op == 0xE || op == 0xF) && in_code(x) && !(op == 0 && code_number(x))) c.code = true;
            if (op >= 0xD && sub == 0xD3 && in_code(c.lines[i].b)) c.code = true;
            if (op == 0xE) i += ((size_t)c.lines[i].b + 7) / 8;
        }
    }
    list.swap(out);
}

std::string read_whole(const std::string &path, bool *there) {
    std::string s;
    FILE *f = fopen(path.c_str(), "rb");
    *there = f != nullptr;
    if (!f) return s;
    char b[4096];
    for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0 && s.size() < (8u << 20);) s.append(b, n);
    fclose(f);
    if (s.compare(0, 3, "\xEF\xBB\xBF") == 0) s.erase(0, 3);
    return s;
}
}  // namespace

void open(const std::vector<std::string> &codes, const std::string &state) {
    std::lock_guard<std::mutex> lk(m);
    list.clear(), holds.clear();
    state_path = state;
    codes_path = codes.empty() ? "" : codes[0];
    for (const std::string &p : codes) {
        bool there;
        const std::string text = read_whole(p, &there);
        if (!there) continue;
        codes_path = p;
        read_codes(text);
        break;
    }
    // the ones on, by name, a line each
    bool there;
    const std::string text = read_whole(state_path, &there);
    std::set<std::string> names;
    for (size_t pos = 0; pos < text.size();) {
        size_t e = text.find('\n', pos);
        if (e == std::string::npos) e = text.size();
        names.insert(trimmed(text.substr(pos, e - pos)));
        pos = e + 1;
    }
    int n = 0;
    for (Cheat &c : list) n += c.on = names.count(c.name) != 0;
    if (!list.empty()) LOG("[cheats] %zu in %s, %d on\n", list.size(), codes_path.c_str(), n);
}

void set_enabled(bool on) { all_on = on; }
bool enabled() { return all_on; }

void tick(u32 buttons) {
    if (!all_on.load(std::memory_order_relaxed)) return;
    std::lock_guard<std::mutex> lk(m);
    bool any = !holds.empty();
    for (const Cheat &c : list) any |= c.on;
    if (!any) return;
    refresh_ranges(false);
    for (const Cheat &c : list)
        if (c.on) run(c, buttons);
    for (const Hold &h : holds) {
        const u32 size = h.type == T_U8 ? 1 : h.type == T_U16 ? 2 : 4;
        if (!can(h.addr, size)) continue;
        if (size == 4) w32(h.addr, h.bits);
        else if (size == 2) w16(h.addr, (u16)h.bits);
        else w8(h.addr, (u8)h.bits);
    }
}

int count() {
    std::lock_guard<std::mutex> lk(m);
    return (int)list.size();
}
std::string name(int i) {
    std::lock_guard<std::mutex> lk(m);
    return i >= 0 && i < (int)list.size() ? list[(size_t)i].name : "";
}
bool on(int i) {
    std::lock_guard<std::mutex> lk(m);
    return i >= 0 && i < (int)list.size() && list[(size_t)i].on;
}
void set(int i, bool on) {
    std::lock_guard<std::mutex> lk(m);
    if (i < 0 || i >= (int)list.size() || list[(size_t)i].on == on) return;
    list[(size_t)i].on = on;
    LOG("[cheats] %s: %s\n", on ? "on" : "off", list[(size_t)i].name.c_str());
}
const char *problem(int i) {
    std::lock_guard<std::mutex> lk(m);
    if (i < 0 || i >= (int)list.size()) return nullptr;
    if (list[(size_t)i].code)
        return "This one changes the game's own code, which is compiled into this port: here it does nothing.";
    if (list[(size_t)i].bad) return "Some of its lines are not codes this port knows: it may not work whole.";
    return nullptr;
}
void save() {
    std::lock_guard<std::mutex> lk(m);
    if (state_path.empty()) return;
    bool any = false;
    for (const Cheat &c : list) any |= c.on;
    if (!any) {
        remove(state_path.c_str());
        return;
    }
    if (FILE *f = fopen(state_path.c_str(), "wb")) {
        for (const Cheat &c : list)
            if (c.on) fprintf(f, "%s\n", c.name.c_str());
        fclose(f);
    }
}

// ---------------------------------------------------------------- the search
// Every aligned place of the memory searched has a bit (kept), and its value at the last search is in a copy of that memory (before).
namespace {
struct Block {
    u32 addr, size;
    u8 *before;
    u32 *kept;  // a bit a place
};
std::vector<Block> blocks;
bool active;
Type stype = T_U32;
u64 n_found;

u32 width(Type t) { return t == T_U8 ? 1 : t == T_U16 ? 2 : 4; }
u32 load(const u8 *p, u32 w) {
    u32 v = 0;
    memcpy(&v, p, w);
    return w == 1 ? v & 0xFF : w == 2 ? le16((u16)v) : le32(v);
}
float as_float(u32 b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
bool equal(Type t, u32 a, u32 v) {
    if (t != T_FLOAT) return a == v;
    // a value on screen is rounded: within half of its last figure's worth, a thousandth at least
    const float x = as_float(a), y = as_float(v);
    return std::isfinite(x) && std::fabs(x - y) <= std::max(0.001f, std::fabs(y) * 1e-5f);
}
bool more(Type t, u32 a, u32 b) { return t == T_FLOAT ? as_float(a) > as_float(b) : a > b; }
void drop_blocks() {
    for (Block &b : blocks) free(b.before), free(b.kept);
    blocks.clear();
    active = false, n_found = 0;
}
// the game's memory there now, in one go (a guest thread may write meanwhile: a place is read whole either way)
void snapshot(const Block &b, u8 *to) { memcpy(to, gptr(b.addr), b.size); }
}  // namespace

bool parse(Type t, const std::string &text, u32 *bits) {
    const std::string s = trimmed(text);
    if (s.empty()) return false;
    char *end = nullptr;
    if (t == T_FLOAT) {
        const float f = strtof(s.c_str(), &end);
        if (*end || !std::isfinite(f)) return false;
        memcpy(bits, &f, 4);
        return true;
    }
    const bool hex = s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    const long long v = strtoll(s.c_str(), &end, hex ? 16 : 10);
    const long long top = t == T_U8 ? 0xFF : t == T_U16 ? 0xFFFF : 0xFFFFFFFFll;
    if (*end || v > top || v < -(top / 2 + 1)) return false;
    *bits = (u32)v & (u32)top;
    return true;
}
std::string show(Type t, u32 bits) {
    char b[32];
    if (t == T_FLOAT) snprintf(b, sizeof b, "%.4g", as_float(bits));
    else snprintf(b, sizeof b, "%u", bits);
    return b;
}

bool search_begin(Type t, const u32 *value) {
    std::lock_guard<std::mutex> lk(m);
    drop_blocks();
    refresh_ranges(true);
    stype = t;
    const u32 w = width(t);
    for (auto &r : ranges) {
        if (in_code(r.first)) continue;
        Block b{};
        b.addr = (r.first + 3) & ~3u;
        if (r.second <= b.addr) continue;
        b.size = (r.second - b.addr) & ~3u;
        if (!b.size) continue;
        const size_t places_n = b.size / w, words = (places_n + 31) / 32;
        b.before = (u8 *)malloc(b.size);
        b.kept = (u32 *)malloc(words * 4);
        if (!b.before || !b.kept) {
            free(b.before), free(b.kept);
            drop_blocks();
            LOG("[cheats] no memory for a search\n");
            return false;
        }
        snapshot(b, b.before);
        for (size_t k = 0; k < words; k++) {
            u32 bits = 0;
            for (size_t j = 0; j < 32 && k * 32 + j < places_n; j++)
                if (!value || equal(t, load(b.before + (k * 32 + j) * w, w), *value)) bits |= 1u << j;
            b.kept[k] = bits;
            n_found += (u64)__builtin_popcount(bits);
        }
        blocks.push_back(b);
    }
    active = true;
    LOG("[cheats] a search: %llu places\n", (unsigned long long)n_found);
    return true;
}

bool search_keep(Keep keep, u32 value) {
    std::lock_guard<std::mutex> lk(m);
    if (!active) return false;
    refresh_ranges(true);
    const u32 w = width(stype);
    n_found = 0;
    for (Block &b : blocks) {
        const size_t places_n = b.size / w, words = (places_n + 31) / 32;
        const bool whole = can(b.addr, b.size);  // (else the game gave that memory back, or part of it: each place asked)
        const u8 *now = gptr(b.addr);
        for (size_t k = 0; k < words; k++) {
            u32 bits = b.kept[k];
            for (u32 left = bits; left; left &= left - 1) {
                const u32 j = (u32)__builtin_ctz(left);
                u8 *old = b.before + (k * 32 + j) * w;
                const u32 a = load(now + (k * 32 + j) * w, w), o = load(old, w);
                const bool ok = !whole && !can(b.addr + (u32)(k * 32 + j) * w, w) ? false : keep == K_EQUAL ? equal(stype, a, value) : keep == K_CHANGED ? a != o : keep == K_SAME ? a == o
                              : keep == K_MORE ? more(stype, a, o) : more(stype, o, a);
                if (!ok) bits &= ~(1u << j);
                const u32 raw = w == 4 ? le32(a) : w == 2 ? le16((u16)a) : a;
                memcpy(old, &raw, w);
            }
            b.kept[k] = bits;
            n_found += (u64)__builtin_popcount(bits);
        }
    }
    LOG("[cheats] the search goes on: %llu places left\n", (unsigned long long)n_found);
    return true;
}
void search_end() {
    std::lock_guard<std::mutex> lk(m);
    drop_blocks();
}
bool searching() {
    std::lock_guard<std::mutex> lk(m);
    return active;
}
Type search_type() { return stype; }
u64 found() {
    std::lock_guard<std::mutex> lk(m);
    return n_found;
}
std::vector<u32> places(size_t most) {
    std::lock_guard<std::mutex> lk(m);
    std::vector<u32> out;
    const u32 w = width(stype);
    for (const Block &b : blocks) {
        const size_t words = (b.size / w + 31) / 32;
        for (size_t k = 0; k < words && out.size() < most; k++)
            for (u32 left = b.kept[k]; left && out.size() < most; left &= left - 1)
                out.push_back(b.addr + (u32)(k * 32 + (size_t)__builtin_ctz(left)) * w);
    }
    return out;
}
u32 read(Type t, u32 addr) { return load(gptr(addr), width(t)); }
void write(Type t, u32 addr, u32 bits) {
    std::lock_guard<std::mutex> lk(m);
    refresh_ranges(true);
    if (!can(addr, width(t))) return;
    if (t == T_U8) w8(addr, (u8)bits);
    else if (t == T_U16) w16(addr, (u16)bits);
    else w32(addr, bits);
    for (Hold &h : holds)
        if (h.addr == addr) h.bits = bits;
}
bool held(u32 addr) {
    std::lock_guard<std::mutex> lk(m);
    for (const Hold &h : holds)
        if (h.addr == addr) return true;
    return false;
}
void hold(Type t, u32 addr, u32 bits, bool on) {
    std::lock_guard<std::mutex> lk(m);
    for (size_t i = 0; i < holds.size(); i++)
        if (holds[i].addr == addr) holds.erase(holds.begin() + (long)i--);
    if (on) holds.push_back({t, addr, bits});
}
bool keep_as_cheat(Type t, u32 addr, u32 bits) {
    Cheat c;
    char b[64];
    snprintf(b, sizeof b, "%08X = %s", addr, show(t, bits).c_str());
    c.name = b, c.on = true;
    c.lines.push_back({(t == T_U8 ? 0x20000000u : t == T_U16 ? 0x10000000u : 0u) | (addr & 0x0FFFFFFFu), bits});
    // (a line has 28 bits of address: a place from 0x10000000 up, as the linear heap's, goes in the offset)
    if (addr >> 28) c.lines = {{0xD3000000u, addr}, {t == T_U8 ? 0x20000000u : t == T_U16 ? 0x10000000u : 0u, bits}, {0xD2000000u, 0}};
    {
        std::lock_guard<std::mutex> lk(m);
        if (codes_path.empty()) return false;
        FILE *f = fopen(codes_path.c_str(), "ab");
        if (!f) return false;
        fprintf(f, "\n[%s]\n", c.name.c_str());
        for (const Line &l : c.lines) fprintf(f, "%08X %08X\n", l.a, l.b);
        fclose(f);
        list.push_back(c);
    }
    save();
    return true;
}
}  // namespace cheats
