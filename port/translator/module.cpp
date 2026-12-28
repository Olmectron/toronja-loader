#if defined(RECOMP_UNIVERSAL) || defined(TRANSLATOR_PC)
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <thread>
#include <unordered_map>

#include "../switch/game_module.h"
#include "emit.h"
#ifndef TRANSLATOR_X64
#include "a64.h"
#endif
#include "translate.h"

namespace translator {
namespace {

constexpr u64 up(u64 v, u64 to) { return (v + to - 1) & ~(to - 1); }

// the program's classes by name, for what finds addresses through RTTI (tools/recomp/rtti.py): {name: the address objects hold}
std::map<std::string, u32> find_classes(const Image &img) {
    std::unordered_map<u32, std::string> names;  // by the address of the string
    u32 low = ~0u, high = 0;
    for (const Segment &s : img.segs) {
        for (u32 k = 0; k < s.len; k++) {  // each string: a number, then a name that long
            u32 e = k, n = 0;
            while (e < s.len && e - k < 4 && s.data[e] >= '0' && s.data[e] <= '9') n = n * 10 + s.data[e++] - '0';
            const u32 at = e;
            auto letter = [&](u8 c) { return (u32)((c | 32) - 'a') < 26u || c == '_'; };
            if (e > k && e < s.len && letter(s.data[e])) {
                while (e < s.len && (letter(s.data[e]) || (u32)(s.data[e] - '0') < 10u)) e++;
                if (e < s.len && !s.data[e] && e - at == n) {
                    const u32 a = s.addr + k;
                    names[a] = std::string((const char *)s.data + at, n), low = std::min(low, a), high = std::max(high, a);
                }
            }
            const void *end = e < s.len ? memchr(s.data + e, 0, s.len - e) : nullptr;
            if (!end) break;
            k = (u32)((const u8 *)end - s.data);
            while (k + 1 < s.len && !s.data[k + 1]) k++;
        }
    }
    auto each = [&](auto work) {  // (a word, the one before it, its address)
        for (const Segment &s : img.segs)
            for (u32 k = 4, w, b = 0; k + 4 <= s.len; k += 4, b = w) {
                if (k == 4) memcpy(&b, s.data, 4);
                memcpy(&w, s.data + k, 4);
                work(w, b, s.addr + k);
            }
    };
    std::unordered_map<u32, const std::string *> types;  // typeinfo objects: the word after the first is the name
    u32 tlow = ~0u, thigh = 0;
    each([&](u32 w, u32, u32 at) {
        if (w < low || w > high) return;
        const auto it = names.find(w);
        if (it != names.end()) types[at - 4] = &it->second, tlow = std::min(tlow, at - 4), thigh = std::max(thigh, at - 4);
    });
    std::map<std::string, u32> out;
    each([&](u32 w, u32 before, u32 at) {  // a primary vtable: 0, the typeinfo, the functions
        if (before || w < tlow || w > thigh) return;
        const auto it = types.find(w);
        if (it == types.end()) return;
        const auto [c, is_new] = out.emplace(*it->second, at + 4);
        if (!is_new) c->second = 0;  // (more than one)
    });
    std::erase_if(out, [](const auto &c) { return !c.second; });
    return out;
}

// a run of functions and where its words are in the module
struct Piece {
    u32 first = 0, count = 0;  // functions (Program::keys)
    Code code;
    u64 at = 0;  // in units (a word; a byte in x86-64 code)
};

#ifdef TRANSLATOR_X64
// Where everything goes in x86-64 code, whose calls reach 2 GB: the pieces, then the code the runtime comes in through
struct Writer {
    Program &p;
    std::vector<Piece> &pieces;
    std::vector<u64> start;  // by function
    Piece enter;
    u64 words = 0;

    Writer(Program &p, std::vector<Piece> &pieces) : p(p), pieces(pieces) {}

    void place() {
        start.assign(p.keys.size(), 0);
        for (Piece &c : pieces) {
            c.at = words = up(words, 16);
            for (u32 f = 0; f < c.count; f++) start[c.first + f] = words + c.code.start[f];
            words += c.code.text.size();
        }
        emit_enter(enter.code);
        enter.at = words = up(words, 16);
        words += enter.code.text.size();
    }
    void resolve(Piece &c, const std::map<u32, u64> &got, u64 imports) const {
        for (const Ref &r : c.code.refs) {
            u64 to = 0;
            switch (r.kind) {
            case Ref::FUNC: to = start[p.index(r.to)]; break;
            case Ref::ENTRY: to = start[p.index(r.to)] - ENTRY_SIZE; break;
            case Ref::RUNTIME: to = imports + 8 * r.to; break;
            case Ref::SLOT: to = got.at(r.to); break;
            case Ref::ENTER: to = enter.at; break;
            }
            const u32 d = to - (c.at + r.at + 4);
            memcpy(&c.code.text[r.at], &d, 4);
        }
    }
};
#else
// what follows every so many pieces: the runtime's functions, and jumps to the functions a bl can't reach (128 MB)
struct Island {
    std::vector<u32> far;  // functions (by number), sorted
    u64 at = 0;
    u32 size() const { return 3 * (IMPORTS + far.size()); }
};

struct Writer {
    Program &p;
    std::vector<Piece> &pieces;
    std::vector<Island> islands;
    std::vector<u32> island_of;  // by piece
    std::vector<u64> start;      // by function, in words
    u64 words = 0;

    Writer(Program &p, std::vector<Piece> &pieces) : p(p), pieces(pieces) {}

    void place() {
        constexpr u64 MB = 1 << 18;  // in words
        start.assign(p.keys.size(), 0), island_of.assign(pieces.size(), 0);
        auto lay = [&] {
            words = 0;
            size_t next = 0;
            for (size_t k = 0; k < pieces.size(); k++) {
                pieces[k].at = words = up(words, 4);
                for (u32 f = 0; f < pieces[k].count; f++) start[pieces[k].first + f] = words + pieces[k].code.start[f];
                words += pieces[k].code.text.size();
                if (next < islands.size() && (k + 1 == pieces.size() || island_of[k + 1] != next)) islands[next].at = words, words += islands[next].size(), next++;
            }
        };
        lay();
        for (size_t k = 0; k < pieces.size(); k++) island_of[k] = pieces[k].at / (40 * MB);
        for (size_t k = 1; k < pieces.size(); k++) island_of[k] = std::min(island_of[k], island_of[k - 1] + 1);
        islands.resize(pieces.empty() ? 1 : island_of.back() + 1);
        for (size_t k = 0; k < pieces.size(); k++)  // (by the places without the islands, so with room to spare)
            for (const Ref &r : pieces[k].code.refs)
                if (r.kind == Ref::FUNC) {
                    const int f = p.index(r.to);
                    if (std::abs((s64)start[f] - (s64)(pieces[k].at + r.at)) > (s64)(112 * MB)) islands[island_of[k]].far.push_back(f);
                }
        for (Island &i : islands) {
            std::sort(i.far.begin(), i.far.end());
            i.far.erase(std::unique(i.far.begin(), i.far.end()), i.far.end());
        }
        lay();
    }

    static void page(u32 *w, u64 at, u64 to) {  // adrp and ldr: from word `at`, the 8 bytes at `to`
        const s64 d = (s64)(to >> 12) - (s64)(at * 4 >> 12);
        w[0] |= (d & 3) << 29 | (d >> 2 & 0x7FFFF) << 5;
    }

    // every ref, now that everything has a place. got: where the module keeps each address
    void resolve(Piece &c, u32 island, const std::map<u32, u64> &got) const {
        const Island &i = islands[island];
        for (const Ref &r : c.code.refs) {
            u32 &w = c.code.text[r.at];
            const u64 at = c.at + r.at;
            if (r.kind == Ref::GOT_PAGE) {
                page(&w, at, got.at(r.to));
                continue;
            }
            if (r.kind == Ref::GOT_LOW) {
                w |= (got.at(r.to) & 0xFFF) / 8 << 10;
                continue;
            }
            u64 to = i.at + 3 * r.to;
            if (r.kind == Ref::FUNC) {
                const u32 f = p.index(r.to);
                const auto it = std::lower_bound(i.far.begin(), i.far.end(), f);
                to = it != i.far.end() && *it == f ? i.at + 3 * (IMPORTS + (it - i.far.begin())) : start[f];
            }
            w |= (to - at) & 0x3FFFFFF;
        }
    }

    std::vector<u32> island_words(const Island &i, u64 imports) const {
        using namespace a64;
        std::vector<u32> out;
        for (u32 k = 0; k < IMPORTS + i.far.size(); k++) {
            const u64 at = i.at + out.size(), to = k < IMPORTS ? imports + 8 * k : start[i.far[k - IMPORTS]] * 4;
            u32 w = ADRP | 16;
            page(&w, at, to);
            out.push_back(w);
            out.push_back(k < IMPORTS ? ldrx(16, 16, to & 0xFFF) : X | add_imm(ADD, 16, 16, to & 0xFFF));
            out.push_back(BR | 16 << 5);
        }
        return out;
    }
};
#endif

// 8-byte addresses to fix on load (DT_RELR): sorted places in, an address and bitmaps of the 63 words after it out
std::vector<u64> relr(const std::vector<u64> &at) {
    std::vector<u64> out;
    for (size_t k = 0; k < at.size();) {
        out.push_back(at[k]);
        for (u64 base = at[k++] + 8;; base += 63 * 8) {
            u64 bits = 0;
            for (; k < at.size() && at[k] < base + 63 * 8; k++) bits |= 1ull << (at[k] - base) / 8;
            if (!bits) break;
            out.push_back(bits << 1 | 1);
        }
    }
    return out;
}

// the read-only and written parts of the module, built up in memory
struct Bytes {
    u64 at;
    std::vector<u8> data;
    u64 end() const { return at + data.size(); }
    u64 add(const void *p, size_t n, size_t align = 8) {
        data.resize(up(end(), align) - at);
        const u64 where = end();
        data.insert(data.end(), (const u8 *)p, (const u8 *)p + n);
        return where;
    }
};

}  // namespace

bool translate(const Source &src, const std::string &out, const Options &opt, Report &report, std::string &why) {
    using game_module::Header, game_module::Table;
    constexpr u32 TABLE = sizeof(Table) / 8, PLACES = TABLE - 2;  // (its words, and the one g_mem's place is in)
    static_assert(PLACES == 7 + IMPORTS);
    const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    const auto progress = [&](int percent) {
        if (opt.progress) opt.progress->store(percent);
    };
    report = {};
    double t = now();
    auto lap = [&](double &ms) {
        const double n = now();
        ms = n - t, t = n;
    };
    progress(0);
    Program p;
    if (!p.find(src, why)) return false;
    lap(report.find_ms), progress(25);
    p.solve();
    lap(report.analyse_ms), progress(45);

    // the functions' code, in pieces that the threads share out
    constexpr u32 per_piece = 256;
    const u32 n = p.keys.size();
    std::vector<Piece> pieces((n + per_piece - 1) / per_piece);
    for (u32 k = 0; k < pieces.size(); k++) pieces[k].first = k * per_piece, pieces[k].count = std::min(per_piece, n - k * per_piece);
    std::atomic<u32> next{0};
    std::atomic<u64> instructions{0};
    auto work = [&] {
        Walk w;
        for (u32 k; (k = next.fetch_add(1)) < pieces.size();) {
            Piece &c = pieces[k];
            u64 count = 0;
            for (u32 f = 0; f < c.count; f++) emit_function(p, c.first + f, w, c.code), count += w.list.size();
            instructions += count;
            progress(45 + 45 * (k + 1) / pieces.size());
        }
    };
    std::vector<std::thread> threads;
    for (int k = 1; k < opt.threads; k++)
        threads.emplace_back([&, k] {
            if (opt.on_thread) opt.on_thread(k);
            work();
        });
    work();
    for (std::thread &th : threads) th.join();
    lap(report.emit_ms), progress(90);
    report.modules = p.cros.mods.size(), report.functions = n, report.instructions = instructions;

    Writer m(p, pieces);
    m.place();
    const u64 text_size = up(m.words * sizeof(Unit), 0x1000);
    const std::map<std::string, u32> classes = find_classes(p.img);

    std::vector<Code::Entry> entries;  // what the table has: not the functions left to the interpreter, which the runtime must not find
    for (const Piece &c : pieces) {
        auto skip = c.code.interpreted.begin();
        for (u32 f = c.first; f < c.first + c.count; f++) {
            if (skip != c.code.interpreted.end() && *skip == f) skip++, report.interpreted++;
            else entries.push_back({p.keys[f], f, 0});
        }
        entries.insert(entries.end(), c.code.resumes.begin(), c.code.resumes.end());
    }
    // (a return point can be in several functions: in any of them it is the same code)
    std::stable_sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.addr < b.addr; });
    entries.erase(std::unique(entries.begin(), entries.end(), [](const auto &a, const auto &b) { return a.addr == b.addr; }), entries.end());
    Bytes ro{text_size, {}};
    const std::vector<Cro> &mods = p.cros.mods;
    const u32 counts[] = {(u32)entries.size(), (u32)classes.size(), (u32)mods.size(), p.cros.has_static};
    const u64 counts_at = ro.add(counts, sizeof counts);
    std::vector<u64> class_names;
    for (const auto &c : classes) class_names.push_back(ro.add(c.first.c_str(), c.first.size() + 1, 1));
    std::vector<u64> module_names;
    for (const Cro &c : mods) module_names.push_back(ro.add(c.name.c_str(), c.name.size() + 1, 1));
    std::map<u32, u64> got = {{G_MEM, 0}, {PREEMPT_FLAG, 0}};  // what the module keeps the address of (Ref::to)
#ifndef TRANSLATOR_X64
    for (const Piece &c : pieces)
        for (const Ref &r : c.code.refs)
            if (r.kind == Ref::GOT_PAGE) got[r.to] = 0;
#else
    // How Windows goes back through the code's frames (a thread that ends, the game's longjmp): the text's, all of them 0x28 bytes, and
    // emit_enter's. Three words each: where from, where to, and the record
    static constexpr u8 frame[] = {1, 4, 1, 0, 4, 0x42, 0, 0}, enter_frame[] = {1, 7, 4, 0, 7, 0x32, 3, 0x70, 2, 0x60, 1, 0x30};
    const u32 frame_at = ro.add(frame, sizeof frame), enter_frame_at = ro.add(enter_frame, sizeof enter_frame), enter_at = m.enter.at;
    const u32 unwind[] = {0, enter_at, frame_at, enter_at, (u32)m.words, enter_frame_at};
    const u64 unwind_at = ro.add(unwind, sizeof unwind);
#endif
    // (the number of addresses to fix, and so where the written part begins, doesn't depend on where they are but for the words' places
    // in their bitmaps: the written part is put after room for the worst case)
    const size_t pointers = entries.size() + classes.size() + mods.size() + got.size() + 7;
    const u64 relr_at = up(ro.end(), 8), data_at = up(relr_at + 16 * pointers, 0x1000);

    struct Entry {  // GuestEntry, GuestClass and GuestCro (cpu.h)
        u32 addr, pad;
        u64 fn;
        u32 entry, pad2;
    };
    struct Class {
        u64 name;
        u32 vptr, pad;
    };
    struct Slot {
        u64 name;
        u32 base, size;
    };
    Bytes data{data_at, {}};
    std::vector<u64> fix;
    auto pointer = [&](u64 at) { fix.push_back(at); };
    std::vector<Entry> es;
    es.reserve(entries.size());
    for (const Code::Entry &x : entries) es.push_back({x.addr, 0, m.start[x.function] * sizeof(Unit) - ENTRY_SIZE, x.number, 0});
    const u64 entries_at = data.add(es.data(), es.size() * sizeof(Entry));
    for (size_t k = 0; k < es.size(); k++) pointer(entries_at + k * sizeof(Entry) + 8);
    std::vector<Class> cs;
    for (const auto &c : classes) cs.push_back({class_names[cs.size()], c.second, 0});
    const u64 classes_at = data.add(cs.data(), cs.size() * sizeof(Class));
    for (size_t k = 0; k < cs.size(); k++) pointer(classes_at + k * sizeof(Class));
    std::vector<Slot> slots;
    for (const Cro &c : mods) slots.push_back({module_names[slots.size()], c.base, c.slot_size()});
    const u64 slots_at = data.add(slots.data(), slots.size() * sizeof(Slot));
    for (size_t k = 0; k < slots.size(); k++) pointer(slots_at + k * sizeof(Slot));
    for (auto &[to, at] : got) {
        const bool function = to != G_MEM && to != PREEMPT_FLAG;
        const u64 v = function ? m.start[p.index(to)] * sizeof(Unit) : 0;
        at = data.add(&v, 8);
        if (function) pointer(at);
    }
    u64 table[TABLE] = {entries_at, counts_at, 0, 0, cs.empty() ? 0 : classes_at, cs.empty() ? 0 : counts_at + 4, 0};
    if (!mods.empty()) table[2] = slots_at, table[3] = counts_at + 8;
    if (p.cros.has_static) table[6] = counts_at + 12;
    table[PLACES] = got[G_MEM], table[PLACES + 1] = got[PREEMPT_FLAG];
    const u64 table_at = data.add(table, sizeof table);
    for (u32 k = 0; k < 7; k++)
        if (table[k]) pointer(table_at + 8 * k);
    const std::vector<u64> fixes = relr(fix);
    ro.add(fixes.data(), fixes.size() * 8);
    ro.data.resize(data_at - ro.at), data.data.resize(up(data.data.size(), 0x1000));

    Header h = {};
    memcpy(h.magic, "3DSNXMOD", 8);
    h.version = game_module::k_version, h.interface_hash = opt.interface_hash, h.translator = k_translator;
    h.text_size = text_size, h.data_at = data_at, h.image_size = data.end(), h.relr_at = relr_at, h.relr_size = fixes.size() * 8;
#ifdef TRANSLATOR_X64
    h.unwind_at = unwind_at;
#endif
    h.table_at = table_at, h.code_size = src.code_size, h.code_hash = game_module::fnv(src.code, src.code_size);

    const std::string tmp = out + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return why = "can't write " + tmp, false;
    setvbuf(f, nullptr, _IOFBF, 1 << 20);
    bool ok = true;
    u64 written = 0;
    auto put = [&](const void *d, size_t size) { ok = ok && fwrite(d, 1, size, f) == size, written += size; };
    std::vector<u8> first(0x1000);
    memcpy(first.data(), &h, sizeof h);
    put(first.data(), first.size());
    auto fill = [&](u64 to) {  // (in the text's words)
#ifdef TRANSLATOR_X64
        static constexpr u32 nops[4] = {0xCCCCCCCC, 0xCCCCCCCC, 0xCCCCCCCC, 0xCCCCCCCC};  // (int3)
#else
        static constexpr u32 nops[4] = {a64::NOP, a64::NOP, a64::NOP, a64::NOP};
#endif
        while (written < 0x1000 + to * sizeof(Unit)) put(nops, std::min<u64>(sizeof nops, 0x1000 + to * sizeof(Unit) - written));
    };
#ifdef TRANSLATOR_X64
    auto place = [&](Piece &c) {
        m.resolve(c, got, table_at + 7 * 8);
        fill(c.at);
        put(c.code.text.data(), c.code.text.size());
        c.code = {};
    };
    for (size_t k = 0; k < pieces.size() && ok; k++) place(pieces[k]), progress(90 + 9 * (k + 1) / pieces.size());
    place(m.enter);
#else
    for (size_t k = 0; k < pieces.size() && ok; k++) {
        Piece &c = pieces[k];
        m.resolve(c, m.island_of[k], got);
        fill(c.at);
        put(c.code.text.data(), c.code.text.size() * 4);
        c.code = {};
        if (k + 1 < pieces.size() && m.island_of[k + 1] == m.island_of[k]) continue;
        const std::vector<u32> w = m.island_words(m.islands[m.island_of[k]], table_at + 7 * 8);
        put(w.data(), w.size() * 4);
        progress(90 + 9 * (k + 1) / pieces.size());
    }
#endif
    fill(text_size / sizeof(Unit));
    put(ro.data.data(), ro.data.size());
    put(data.data.data(), data.data.size());
    ok = !fclose(f) && ok;
    if (ok) remove(out.c_str()), ok = !rename(tmp.c_str(), out.c_str());
    if (!ok) return remove(tmp.c_str()), why = "can't write " + out + " (is the card full?)", false;
    report.bytes = written;
    lap(report.write_ms), progress(100);
    return true;
}

}  // namespace translator
#endif
