#if defined(RECOMP_UNIVERSAL) || defined(TRANSLATOR_PC)
#include "program.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace translator {

void Walk::sort(const Image &img) {
    std::sort(list.begin(), list.end(), [](const Ins *a, const Ins *b) { return a->addr < b->addr; });
    for (size_t k = 0; k < list.size(); k++) pos[img.slot(list[k]->addr)] = k;
}

int Program::index(u32 key) const {
    const auto it = std::lower_bound(keys.begin(), keys.end(), key);
    return it != keys.end() && *it == key ? (int)(it - keys.begin()) : -1;
}

bool Program::find(const Source &src, std::string &why) {
    std::map<std::string, std::vector<u8>> files;
    for (const Source::RomFs &r : {src.romfs, src.update})
        if (r.file && !read_modules(r.file, r.at, files, why)) return false;
    if (!replace_modules(src.modules, files, why)) return false;
    if (!cros.link(std::move(files), why)) return false;
    img.set(src.code, src.code_size, src.text, src.text_size, src.text_pages, src.ro, src.ro_size, src.data, src.data_size, src.added, src.added_count);
    for (u32 k = 0; k < src.switching_count; k++) img.switching[src.switching[k].at] = src.switching[k].other;
    find_entries(src.text_size);
    for (u32 k = 0; k < src.added_count; k++) added_entries(src.added[k]);
    find_vfp_vectors();
    safe.assign(src.added, src.added + src.added_count);
    for (u32 k = 0; k < src.safe_count; k++) safe.push_back(src.safe[k]), added_entries(src.safe[k]);
    find_safe_ranges(src.text_size);
    if (!cros.mods.empty()) img.add(cros), extra_entries = cros.entries;
    discover();
    whole_pieces();
    return true;
}

// ------------------------------------------------------------ instructions

Ins *Program::decode(u32 addr, u32 th) {
    const u32 s = img.slot(addr);
    if (s == ~0u || (!th && addr & 3)) return nullptr;
    Ins *&c = cache[th][th ? s : s / 2];
    if (c) return c;
    u32 w, w2 = 0;
    if (th ? !img.read16(addr, w) : !img.read32(addr, w)) return nullptr;
    constexpr u32 block = 8192;
    if (blocks.empty() || used == block) blocks.emplace_back(new Ins[block]), used = 0;
    Ins &i = blocks.back()[used++];
    if (th) {
        if (!img.read16(addr + 2, w2)) w2 = 0;
        decode_thumb(i, addr, w, w2, img);
        fixup_thumb(i);
    } else {
        decode_arm(i, addr, w, img);
        if (i.kind != OP || (w & 0x0FEF0000) == 0x008F0000) fixup_arm(i);
    }
    return c = &i;
}

int Program::switch8_index(u32 t) {
    u32 w[6];
    for (int k = 0; k < 6; k++)
        if (!img.read32(t + 4 * k, w[k])) return -1;
    if (w[0] != 0xE55EC001) return -1;
    const u32 r = w[1] >> 16 & 15;
    if (w[2] >> 28 == 3) std::swap(w[2], w[3]);  // (the two loads come in either order: the other way in a game of 2011)
    const bool is = r < 12 && w[1] == (0xE150000C | r << 16) && w[2] == (0x27DE000C | r << 12) && w[3] == (0x37DE0000 | r << 12 | r) &&
                    w[4] == (0xE08EC080 | r) && w[5] == 0xE12FFF1C;
    return is ? (int)r : -1;
}

void Program::switch8(Ins &i, int ri) {
    const u32 tab = i.link, lr = tab | 1;
    u32 n, o;
    if (!img.read8(tab, n)) return;
    std::vector<u32> t;
    for (u32 k = 0; k <= n; k++) {
        if (!img.read8(tab + 1 + k, o) || !img.in_text((lr + 2 * o) & ~1u)) return;
        t.push_back(lr + 2 * o);
    }
    std::sort(t.begin(), t.end());
    t.erase(std::unique(t.begin(), t.end()), t.end());
    i.kind = JMP, i.target = i.link = 0, i.table = (s32)tables.size();
    i.rd = 1ull << ri | 1ull << 12, i.wr = 1ull << ri | 1ull << 12 | 1ull << 14, i.flags_wr = ALL;
    tables.push_back(std::move(t));
}

void Program::fixup_thumb(Ins &i) {
    const u32 hw = i.word;
    if (i.kind == CALL && !(i.target & 1)) {
        const int ri = switch8_index(i.target);
        if (ri >= 0) switch8(i, ri);
    }
    if ((hw & 0xFF87) == 0x4700 && i.kind == JMP && !i.ret) {  // pop {..., rX}; bx rX
        const u32 rm = hw >> 3 & 15;
        u32 a = i.addr - 2, p;
        bool have = img.read16(a, p);
        while (have && (p & 0xFF80) == 0xB000) have = img.read16(a -= 2, p);
        if (rm < 8 && have && (p & 0xFF00) == 0xBC00 && p >> rm & 1) i.ret = true;
    }
    if ((hw & 0xFF78) == 0x4478 && !(hw & 0x80)) {  // ldr rX, [pc, #n]; add rX, pc
        const u32 rx = hw & 7;
        for (u32 back = 1; back < 7; back++) {
            const u32 pa = i.addr - 2 * back;
            u32 p, lit;
            if (!img.read16(pa, p)) break;
            if ((p & 0xFF00) == (0x4800 | rx << 8)) {
                if (img.ro_read(((pa + 4) & ~3u) + (p & 0xFF) * 4, lit)) {
                    const u32 v = i.addr + 4 + lit;
                    pc_rel_ptrs.insert(v);
                    if (back == 1) rel_tables.insert(v);
                }
                break;
            }
            const u32 top = p >> 11;
            if ((p & 7) == rx && top != 0x1D && top != 0x1E && top != 0x1F && (p & 0xF800) != 0x6000 && (p & 0xF800) != 0x9000) break;
        }
    }
}

void Program::fixup_arm(Ins &i) {
    if ((i.kind == CALL || i.kind == B) && !img.in_text(i.target & ~1u)) {
        i.kind = UDF;
        return;
    }
    u32 p, lit;
    if (i.kind == CALL && !(i.target & 1) && img.read32(i.target, p) && (p & 0x0FFF0FFF) == 0x049E0004 && p >> 28 == 14)
        i.link = i.addr + 8, i.size = 8;  // (an argument word after the call)
    if (i.kind == JMP && !i.ret) {  // mov lr, pc / add lr, pc, #n and then a write to pc: a call
        u32 link = 0, back;
        for (back = 1; back < 17; back++) {
            const u32 pa = i.addr - 4 * back;
            if (!img.read32(pa, p)) break;
            if (p == 0xE1A0E00F) {
                link = pa + 8;
                break;
            }
            if ((p & 0xFFFFF000) == 0xE28FE000) {
                link = pa + 8 + ror(p & 0xFF, (p >> 8 & 15) * 2);
                break;
            }
            const u32 t = p >> 25 & 7;
            if ((p >> 12 & 15) >= 14 || t == 4 || t == 5) break;
        }
        if (link > i.addr && (back <= 2 || link == i.addr + 4)) i.kind = ICALL, i.link = link, i.size = link - i.addr;
    }
    if (i.kind == OP && (i.word & 0x0FEF0000) == 0x008F0000 && !(i.word & 0xFF0)) {  // add rX, pc, rY with rY from a literal
        const u32 ry = i.word & 15;
        for (u32 back = 1; back <= 4; back++) {
            if (!img.read32(i.addr - 4 * back, p)) break;
            if ((p & 0x0FFFF000) == (0x059F0000 | ry << 12)) {
                if (img.ro_read(i.addr - 4 * back + 8 + (p & 0xFFF), lit)) pc_rel_ptrs.insert(i.addr + 8 + lit);
                break;
            }
            if ((p >> 12 & 15) == ry) break;
        }
    }
    if (i.kind == OP && (i.word & 0x0FFF0FF0) == 0x008F0000 && i.word >> 28 == 14) {  // add rX, pc, rX: a table's base
        const u32 rx = i.word >> 12 & 15;
        if ((i.word & 15) == rx && img.read32(i.addr - 4, p) && (p & 0x0FFFF000) == (0x059F0000 | rx << 12) &&
            img.ro_read(i.addr + 4 + (p & 0xFFF), lit))
            rel_tables.insert(i.addr + 8 + lit);
    }
}

// ------------------------------------------------------------ switches

s32 Program::jump_table(Ins &i, u32 th) {
    std::vector<u32> t;
    if (!(th ? thumb_table(i, t) : arm_table(i, t)) || t.empty()) return -1;
    tables.push_back(std::move(t));
    return (s32)tables.size() - 1;
}

bool Program::arm_table(const Ins &i, std::vector<u32> &t) {
    const u32 w = i.word, a = i.addr, rm = w & 15;
    const bool ldr = (w & 0x0FFFFFF0) == 0x079FF100, add = (w & 0x0FFFFFF0) == 0x008FF100;
    if (!ldr && !add) return false;
    if (add && byte_table(a, rm, t)) return true;
    t.clear();
    u32 n = 0, p;
    bool known = false;
    for (u32 back = 1; back < 6; back++) {
        if (!img.read32(a - 4 * back, p)) break;
        if ((p & 0x0FFFF000) == (0x03500000 | rm << 16)) {
            const u32 imm = ror(p & 0xFF, (p >> 8 & 15) * 2);
            if (i.cond == 3) n = imm, known = true;
            else if (i.cond == 9) n = imm + 1, known = true;
            break;
        }
    }
    for (u32 k = 0; k < (known ? n : 1024); k++) {
        const u32 v = a + 8 + 4 * k;
        if (ldr) {
            if (!img.read32(v, p) || !img.in_text(p & ~1u)) {
                if (!known) break;
                return false;
            }
            t.push_back(p & 1 ? p : p & ~3u);
        } else {
            t.push_back(v);
            if (!known && (!img.read32(v, p) || p >> 24 != 0xEA)) break;
        }
    }
    return true;
}

bool Program::writes(u32 a, u32 r) {
    const Ins *i = decode(a, 0);
    if (!i) return true;
    if (i->kind != OP) return (i->kind == CALL || i->kind == ICALL || i->kind == SVC) && (r < 4 || r == 12);
    return i->wr >> r & 1;
}

bool Program::byte_table(u32 a, u32 rm, std::vector<u32> &t) {
    u32 p, q, w;
    if (!img.read32(a - 4, p) || p >> 28 != 14 || (p >> 12 & 15) != rm) return false;
    const u32 form = p & 0x0FF00FF0, rb = p >> 16 & 15, rx = p & 15;
    u32 size = 1, first = 2;
    bool sgn = false;
    if (form == 0x019000D0) {
        sgn = true;
    } else if (form == 0x019000B0 || form == 0x019000F0) {
        sgn = form == 0x019000F0, size = 2, first = 3;
        if (!img.read32(a - 8, q) || (q != (0xE0800000 | rb << 16 | rb << 12 | rx) && q != (0xE0800000 | rx << 16 | rb << 12 | rb) &&
                                      q != (0xE0800000 | rx << 16 | rx << 12 | rx)))
            return false;
    } else if (form != 0x07D00000) {
        return false;
    }
    u32 n = 0, base = 0;
    bool have_n = false, have_base = false;
    for (u32 back = first; back < 40 && !(have_n && have_base); back++) {
        const u32 at = a - 4 * back;
        if (!img.read32(at, w)) return false;
        if (!have_n && (w & 0x0FFFF000) == (0x03500000 | rx << 16) && w >> 28 == 14) {
            const u32 imm = ror(w & 0xFF, (w >> 8 & 15) * 2);
            for (u32 f = at + 4; f < a - 4 && !have_n; f += 4) {
                const Ins *b = decode(f, 0);
                if (b && b->kind == B && (b->cond == 2 || b->cond == 8)) n = b->cond == 8 ? imm + 1 : imm, have_n = true;
            }
            if (!have_n) return false;
        } else if (!have_n && writes(at, rx)) {
            return false;
        }
        if (!have_base && writes(at, rb)) {
            if ((w & 0x0F7FF000) != (0x051F0000 | rb << 12) || w >> 28 != 14) return false;
            if (!img.ro_read(at + 8 + (w & 0x00800000 ? w & 0xFFF : 0u - (w & 0xFFF)), base)) return false;
            have_base = true;
        }
    }
    if (!have_n || !have_base || !n || n > 1024) return false;
    for (u32 k = 0; k < n; k++) {
        u32 v;
        if (size == 2 ? !img.read16(base + 2 * k, v) : !img.read8(base + k, v)) return false;
        if (sgn) v = (u32)sx(v, size == 2 ? 16 : 8);
        const u32 to = a + 8 + 4 * v;
        if (!img.in_text(to)) return false;
        t.push_back(to);
    }
    return true;
}

bool Program::thumb_table(const Ins &i, std::vector<u32> &t) {
    const u32 a = i.addr, hw = i.word, rx = hw >> 3 & 15;
    if ((hw & 0xFF87) != 0x4487 || rx > 7) return false;
    u32 h[4], p, q;
    for (u32 k = 0; k < 4; k++)
        if (!img.read16(a - 2 * (k + 1), h[k])) return false;
    if (h[0] != (0x1800 | rx << 6 | rx << 3 | rx) && h[0] != (0x0040 | rx << 3 | rx)) return false;
    // the other form, with the table's address from an adr: adr rB, table; ldrb rX, [rB, rI]; adds rX, rX, rX; add pc, rX
    if ((h[1] & 0xFE07) == (0x5C00 | rx) && (h[2] & 0xFF00) == (0xA000 | (h[1] >> 3 & 7) << 8)) {
        const u32 ri = h[1] >> 6 & 7, at = ((a - 6 + 4) & ~3u) + (h[2] & 0xFF) * 4;
        u32 n = 0;
        if (ri == (h[1] >> 3 & 7)) return false;
        for (u32 back = 4; back < 14 && !n; back++) {
            if (!img.read16(a - 2 * back, p)) break;
            if ((p & 0xFF00) != (0x2800 | ri << 8)) continue;
            for (u32 f = a - 2 * back + 2; f < a - 6; f += 2)
                if (img.read16(f, q) && ((q & 0xFF00) == 0xD200 || q == 0xD300)) {  // (bcc over a b to the default, when that is far)
                    n = p & 0xFF;
                    break;
                }
            break;
        }
        for (u32 x = 0; x < n; x++) {
            u32 v;
            if (!img.read8(at + x, v) || !img.in_text(a + 4 + 2 * v)) return false;
            t.push_back((a + 4 + 2 * v) | 1);
        }
        return n != 0;
    }
    u32 size, k;
    if ((h[1] & 0xF83F) == (0x7800 | rx << 3 | rx)) size = 1, k = h[1] >> 6 & 31;
    else if ((h[1] & 0xF83F) == (0x8800 | rx << 3 | rx)) size = 2, k = (h[1] >> 6 & 31) * 2;
    else return false;
    if (h[2] != (0x4478 | rx)) return false;
    const bool own = size == 1 && (h[3] & 0xFFC7) != rx;  // (no movs: the index is in rX already)
    if (size == 2 && (h[3] & 0xFFC7) != (0x0040 | rx)) return false;
    const u32 ri = own ? rx : h[3] >> 3 & 7;
    u32 n = 0;
    for (u32 back = own ? 4 : 5; back < 14; back++) {
        if (!img.read16(a - 2 * back, p)) break;
        if ((p & 0xFF00) != (0x2800 | ri << 8)) continue;
        for (u32 f = a - 2 * back + 2; f < (own ? a - 6 : a - 8); f += 2)
            if (img.read16(f, q) && ((q & 0xFF00) == 0xD200 || q == 0xD300)) {  // (bcc over a b to the default, when that is far)
                n = p & 0xFF;
                break;
            }
        break;
    }
    if (!n) return false;
    const u32 base = a - 2 + k;
    for (u32 x = 0; x < n; x++) {
        u32 v;
        if (size == 1 ? !img.read8(base + x, v) : !img.read16(base + 2 * x, v)) return false;
        const u32 to = a + 4 + 2 * v;
        if (!img.in_text(to)) return false;
        t.push_back(to | 1);
    }
    return true;
}

// ------------------------------------------------------------ functions

static bool is_trap(const Ins &i) {  // a stop the compiler wrote, not data
    if (i.thumb) return (i.word & 0xFF00) == 0xDE00 || (i.word & 0xFF00) == 0xBE00;
    return (i.word & 0xFFF000F0) == 0xE7F000F0 || (i.word & 0x0FF000F0) == 0x01200070;
}

void Program::explore(u32 key, Walk &w, u32 limit) {
    static thread_local std::vector<u32> work;
    w.begin(img.slots);
    const u32 th = w.th = key & 1, start = w.start = key & ~1u;
    w.key = key;
    work.assign(1, start);
    while (!work.empty()) {
        const u32 a = work.back();
        work.pop_back();
        const u32 s = img.slot(a);
        if (s != ~0u && w.stamp[s] == w.epoch) continue;
        Ins *const i = decode(a, th);
        if (!i) {
            w.ok = false;
            continue;
        }
        w.stamp[s] = w.epoch, w.pos[s] = w.list.size();
        w.list.push_back(i);
        if (limit && w.list.size() > limit) return;
        if (i->kind == B) {
            if (i->target == start || !is_func(i->target | th)) work.push_back(i->target);
        } else if (i->kind == JMP) {
            if (i->table == -2) i->table = jump_table(*i, th);
            if (i->table >= 0)
                for (u32 t : tables[i->table])
                    if ((t & 1) == th) work.push_back(t & ~1u);
        } else if (i->kind == UDF && !is_trap(*i)) {
            w.ok = false;
        }
        if (i->falls_through()) {
            const u32 next = a + i->size;
            if (next == start || !is_func(next | th)) work.push_back(next);  // (else a tail call into the next function)
        }
    }
}

bool Program::saves_lr(u32 key) {
    const u32 th = key & 1;
    u32 a = key & ~1u;
    for (int k = 0; k < 4; k++, a += 4) {
        const Ins *i = decode(a, th);
        if (!i || i->cond != 14) return false;
        const u32 w = i->word;
        if (th) return (w & 0xFF00) == 0xB500;
        if ((w & 0xFFFF4000) == 0xE92D4000 || w == 0xE52DE004) return true;
        if ((w & 0xFFF00FF0) != 0xE1A00000 || (w >> 12 & 15) >= 13) return false;  // (mov rd, rm may come first)
    }
    return false;
}

// whether the instruction before key's is one nothing runs on from: bx, a pop into pc, b. Up to 8 words can be between them, constants
// or padding: none that would always run
bool Program::follows_end(u32 key) {
    const u32 a = key & ~1u;
    u32 w;
    if (!img.in_text(a) || (!(key & 1) && a & 3)) return false;
    if (key & 1) {
        if (!img.read32((a - 2) & ~3u, w)) return false;
        const u32 h = a & 2 ? w & 0xFFFF : w >> 16;
        return (h & 0xFF87) == 0x4700 || (h & 0xFF00) == 0xBD00;
    }
    for (u32 k = 1; k <= 9 && img.read32(a - 4 * k, w); k++) {
        if (w >> 28 != 0xE) continue;
        return (w & 0xFFFFFFF0) == 0xE12FFF10 || (w & 0xFFFF8000) == 0xE8BD8000 || w == 0xE49DF004 || w >> 24 == 0xEA;
    }
    return false;
}

bool Program::plausible_entry(u32 key) {
    const u32 th = key & 1, a = key & ~1u;
    if (!img.in_text(a) || (!th && a & 3)) return false;
    const Ins *i = decode(a, th);
    if (!i || i->kind == UDF || i->cond != 14) return false;
    explore(key, probe, 20000);
    return probe.ok;
}

u32 Program::prologue_saved(u32 key) {
    const Ins *i = decode(key & ~1u, key & 1);
    if (!i) return 0;
    if (key & 1) return (i->word & 0xFE00) == 0xB400 ? i->word & 0xF0 : 0;
    return (i->word & 0xFFFF0000) == 0xE92D0000 ? i->word & 0xFF0 : 0;
}

void Program::find_entries(u32 text_size) {
    const Segment &s = *img.seg_of(img.entry);
    const u32 base = s.addr, n = std::min(text_size, s.len) / 4, end = base + n * 4;
    std::vector<u32> word(n);
    memcpy(word.data(), s.data, n * 4);
    auto plausible = [&](u32 t) {
        if (t & 3 || t < base || t >= end) return false;
        const u32 w = word[(t - base) / 4];
        return w >> 28 != 0xF && w;
    };
    u32 low = ~0u, high = 0;  // of the tables' targets
    for (u32 k = 0; k < n; k++) {
        const u32 w = word[k], a = base + 4 * k;
        if ((w & 0xFFFF4000) == 0xE92D4000 || w == 0xE52DE004 || ((w & 0xFFFF0000) == 0xE92D0000 && k && (word[k - 1] & 0xFFFF8000) == 0xE8BD8000)) {
            extra.insert(a);
        } else if (w >> 28 != 0xF && (w & 0x0FFFFFF0) == 0x012FFF30) {
            if (plausible(a + 4)) extra.insert(a + 4);
        } else if (w >> 28 != 0xF && ((w & 0x0FFFF000) == 0x028FE000 || (w & 0x0FFFF000) == 0x024FE000 || (w & 0x0FFFFFFF) == 0x01A0E00F)) {
            const u32 imm = ror(w & 0xFF, (w >> 8 & 15) * 2);
            const u32 t = a + 8 + ((w & 0x0FFFFFFF) == 0x01A0E00F ? 0 : (w & 0x0FFFF000) == 0x028FE000 ? imm : 0u - imm);
            if (plausible(t)) extra.insert(t);
        } else if ((w & 0xFFFF0000) == 0xE24F0000) {  // sub rB, pc, #table ... add pc, rX, rB: a table of offsets from its own start
            const u32 rb = w >> 12 & 15, table = a + 8 - ror(w & 0xFF, (w >> 8 & 15) * 2);
            bool hit = false;
            for (u32 j = k + 1; j < std::min(k + 16, n); j++) {
                const u32 x = word[j];
                if ((x & 0xFFF0FFF0) == 0xE080F000 && (rb == (x >> 16 & 15) || rb == (x & 15))) {
                    hit = true;
                    break;
                }
                if (!(x >> 26 & 3) && (x >> 12 & 15) == rb && x >> 28 == 0xE) break;
            }
            if (!hit || table < base || table >= end || table & 3) continue;
            u32 p = table;
            for (int c = 0; p + 4 <= end && c < 4096; p += 4, c++) {
                const u32 off = word[(p - base) / 4], t = table + off;
                if (!off || !plausible(t) || (off > 0x100000 && off < 0xFFF00000)) break;
                extra.insert(t);
                low = std::min(low, t), high = std::max(high, t);
            }
        }
    }
    if (!high) return;
    // code after any jump near the tables' targets is hand-written too, and can be a target
    const s64 lo = ((s64)low - 0x1000 - base) / 4, hi = ((s64)high + 0x1000 - base) / 4;
    for (s64 k = std::max<s64>(lo, 1); k < std::min<s64>(hi, n); k++) {
        const u32 w = word[k], b = word[k - 1];
        const bool jumped = (b & 0xFFFF8000) == 0xE8BD8000 || b >> 24 == 0xEA || b == 0xE12FFF1E || b == 0xE49DF004 || (b & 0xFFF0F000) == 0xE080F000;
        if (w >> 28 == 0xE && (jumped || (b & 0xFFFF4000) == 0xE92D4000 || b == 0xE52DE004)) extra.insert(base + 4 * (u32)k);
    }
}

// build3ds.py's mod_entries: the functions in code a mod added, which calls from the game's code don't all lead to
void Program::added_entries(const Range &r) {
    const auto word = [&](u32 a) {
        u32 v;
        return img.read32(a, v) ? v : 0;
    };
    for (u32 a = r.lo & ~3u; a < r.hi; a += 4) {
        const u32 w = word(a), p = word(a - 4), q = p & 0x0FF00FF0;
        if ((w & 0xFFFF4000) == 0xE92D4000) extra.insert(a);
        // "add pc, pc, rN, lsl #n" into unrolled code (a division's steps): every instruction after it can be where it lands
        const bool table = p >> 28 == 14 && (p >> 12 & 15) == (w & 15) && (q == 0x07D00000 || q == 0x019000D0 || q == 0x019000B0 || q == 0x019000F0);
        if ((w & 0x0FEFF010) != 0x008FF000 || table) continue;
        int branches = 0;
        for (u32 k = 0; k < 8; k++) branches += (word(a + 8 + 4 * k) >> 25 & 7) == 5;
        if (branches >= 4) continue;
        for (u32 x = a + 8; x < std::min(r.hi, a + 8 + 0x800); x += 4) {
            extra.insert(x);
            const u32 v = word(x);
            if (v == 0xE12FFF1E || (v & 0xFFFF8000) == 0xE8BD8000 || v >> 24 == 0xEA) break;
        }
    }
}

// whether the code at word i is a setjmp (gen.py's setjmp_like)
static bool setjmp_like(const std::vector<u32> &w, u32 i) {
    const u32 n = w.size();
    bool lr = false, sp = false;
    for (u32 j = i; j < std::min(i + 40, n); j++) {
        const u32 x = w[j], rn = x >> 16 & 15;
        if (x >> 28 != 0xE) continue;
        if ((x & 0x0E100000) == 0x08000000 && !rn) {
            lr |= (x & 0x4000) != 0, sp |= (x & 0x2000) != 0;
        } else if ((x & 0x0C100000) == 0x04000000 && !rn) {
            sp |= (x >> 12 & 15) == 13, lr |= (x >> 12 & 15) == 14;
        } else if (x == 0xE3A00000 || x == 0xE3B00000) {
            if (!lr || !sp) return false;
            for (u32 k = j + 1; k < std::min(j + 24, n); k++) {
                const u32 y = w[k];
                if (y == 0xE12FFF1E) return true;
                const bool buffer = (y & 0x0E100000) == 0x08000000 && !(y >> 16 & 15);
                if (!buffer && (y & 0x0E000000) != 0x0C000000 && y != 0xE1A00000) return false;
            }
            return false;
        } else if (x == 0xE12FFF1E || (x & 0x0E000000) == 0x0A000000) {
            return false;
        }
    }
    return false;
}

void Program::find_setjmp() {
    const Segment &s = *img.seg_of(img.entry);
    const u32 n = s.len / 4;
    std::vector<u32> w(n);
    memcpy(w.data(), s.data, n * 4);
    u32 before = 0;
    for (u32 k = 0; k < n; k++)
        if ((w[k] & 0xFFDF0000) == 0xE8800000 && w[k] & 0x6000 && setjmp_like(w, k)) {
            if (setjmp.empty() || k - before > 8) setjmp.insert(s.addr + 4 * k);
            before = k;
        }
    if (setjmp.empty()) return;
    for (u32 k = 0; k < n; k++)
        if ((w[k] & 0x0F000000) == 0x0B000000 && w[k] >> 28 != 0xF && setjmp.count(s.addr + 4 * k + 8 + ((u32)sx(w[k] & 0xFFFFFF, 24) << 2)))
            extra.insert(s.addr + 4 * k + 4);
}

void Program::find_vfp_vectors() {
    const Segment &s = *img.seg_of(img.entry);
    auto word = [&](u32 k) {
        u32 v;
        return memcpy(&v, s.data + 4 * k, 4), v;
    };
    std::vector<u32> at;
    for (u32 k = 0; k < s.len / 4; k++)
        if ((word(k) & 0x0FFF0FFF) == 0x0EE10A10 && word(k) >> 28 != 0xF) at.push_back(k);
    img.vec.clear();
    for (size_t n = 0; n + 1 < at.size(); n++) {
        const u32 k = at[n], rt = word(k) >> 12 & 15;
        bool sets = false;
        for (u32 j = k > 6 ? k - 6 : 0; j < k; j++) {
            const u32 x = word(j);
            if ((x & 0x0FF00000) == 0x03800000 && (x >> 12 & 15) == rt && ror(x & 0xFF, 2 * (x >> 8 & 15)) & 0x370000) sets = true;
        }
        if (sets && at[n + 1] - k < 0x800) img.vec.push_back({s.addr + 4 * k + 4, s.addr + 4 * at[n + 1]});
    }
}

// Hand-written code that keeps values in any register across its own calls (a video decoder that many games have: tables of offsets from
// their own start, 8 of them or more) and games that switch stacks with setjmp and longjmp, where every function may be gone back into
void Program::find_safe_ranges(u32 text_size) {
    const Segment &s = *img.seg_of(img.entry);
    const u32 n = std::min(text_size, s.len) / 4, base = s.addr;
    std::vector<u32> w(n);
    memcpy(w.data(), s.data, n * 4);

    const auto target = [&](u32 k) {  // the word a bl at word k goes to, ~0: none
        if ((w[k] & 0x0F000000) != 0x0B000000 || w[k] >> 28 == 0xF) return ~0u;
        const s64 t = (s64)k + 2 + sx(w[k] & 0xFFFFFF, 24);
        return t >= 0 && t < n ? (u32)t : ~0u;
    };
    const auto stores_lr = [](u32 x) { return x >> 28 == 0xE && ((x & 0x0FFF0000) == 0x08A00000 || (x & 0x0FFF0000) == 0x08800000) && x & 1 << 14; };
    const auto is_setjmp = [&](u32 k) {
        if (k + 3 > n || !stores_lr(w[k])) return false;
        for (u32 j = k; j < k + 3; j++)
            if (w[j] == 0xE480D004 || w[j] == 0xE580D000 || (stores_lr(w[j]) && w[j] & 1 << 13)) return true;
        return false;
    };
    const auto is_longjmp = [&](u32 k) {
        bool sp = false, ret = false, ldm = false;
        for (u32 j = k; j < std::min(k + 20, n); j++)
            sp |= (w[j] & 0xFFFFFFF0) == 0xE1A0D000, ret |= w[j] == 0xE12FFF1E, ldm |= (w[j] >> 25 & 7) == 4 && w[j] & 1 << 20 && w[j] & 1 << 14;
        return sp && ret && ldm;
    };
    // or one function that does both: it leaves its registers, sp and lr in r0's buffer, takes r1's and returns, on the other stack
    const auto swaps = [&](u32 k) {
        if ((w[k] & 0xFFDF6000) != 0xE8806000) return false;
        bool loaded = false;
        for (u32 j = k + 1; j < std::min(k + 7, n); j++) {
            if (w[j] == 0xE12FFF1E) return loaded;
            if ((w[j] >> 25 & 7) != 4 && (w[j] >> 25 & 7) != 6) return false;  // (nothing but the two register files)
            loaded |= (w[j] & 0xFFDF6000) == 0xE8916000;
        }
        return false;
    };
    for (u32 k = 0; k < n; k++) {
        if (swaps(k)) {
            safe.assign(1, {0, ~0u});
            return;
        }
        const u32 t = target(k);
        if (t == ~0u || !is_setjmp(t)) continue;
        for (u32 j = k + 1; j < std::min(k + 17, n); j++)
            if (const u32 u = target(j); u != ~0u && is_longjmp(u)) {
                safe.assign(1, {0, ~0u});
                return;
            }
    }

    std::vector<u32> sites;
    for (u32 k = 0; k < n; k++) {
        if (w[k] >> 28 != 0xE || (w[k] & 0x0FEF0000) != 0x024F0000) continue;  // sub/add rB, pc, #n
        const u32 rb = w[k] >> 12 & 15;
        for (u32 j = k + 1; j < std::min(k + 16, n); j++) {
            const u32 x = w[j];
            if ((x & 0xFFF0FFF0) == 0xE080F000 && (rb == (x >> 16 & 15) || rb == (x & 15))) {  // add pc, rX, rB
                sites.push_back(base + 4 * k);
                break;
            }
            if (!(x >> 26 & 3) && (x >> 12 & 15) == rb) break;
        }
    }
    constexpr u32 margin = 64 << 10;
    if (sites.size() >= 8) safe.insert(safe.begin(), {sites[0] - margin, sites.back() + margin});
}

void Program::whole_pieces() {
    if (safe.empty() || (safe[0].lo == 0 && safe[0].hi == ~0u)) return;
    std::vector<u32> starts;
    for (u32 k : keys)
        if (starts.empty() || starts.back() != (k & ~1u)) starts.push_back(k & ~1u);
    const auto after = [&](u32 a) {  // the next function's start
        const auto it = std::upper_bound(starts.begin(), starts.end(), a);
        return it != starts.end() ? *it : a + 4;
    };
    const auto pushes_first = [&](u32 key) {
        const Ins *i = decode(key & ~1u, key & 1);
        return i && (key & 1 ? (i->word & 0xFE00) == 0xB400 : (i->word & 0x0FFF0000) == 0x092D0000);
    };
    const auto within = [&](u32 a) { return is_safe(a); };
    Walk w;
    // the pieces the code at key runs on into, past its end (falls) or also by a jump; whether it takes registers off the stack
    const auto goes_on = [&](u32 key, std::vector<u32> &falls, std::vector<u32> &all) {
        const u32 th = key & 1;
        bool pops = false;
        explore(key, w);
        falls.clear(), all.clear();
        for (const Ins *i : w.list) {
            const u32 next = i->addr + i->size;
            if (i->falls_through() && w.at(img, next) < 0 && is_func(next | th)) falls.push_back(next | th), all.push_back(next | th);
            if (i->kind == B && i->target != w.start && is_func(i->target | th)) all.push_back(i->target | th);
            pops |= th ? (i->word & 0xFE00) == 0xBC00 : (i->word & 0x0FFF0000) == 0x08BD0000;
        }
        return pops;
    };
    std::map<u32, bool> memo;
    const auto unframed = [&](u32 key) {  // a piece of the function before it, not a function of its own
        if (const auto it = memo.find(key); it != memo.end()) return it->second;
        memo[key] = false;
        if (saves_lr(key)) return false;
        std::set<u32> seen = {key};
        std::vector<u32> todo = {key}, falls, all;
        while (!todo.empty()) {
            const u32 k = todo.back();
            todo.pop_back();
            if (goes_on(k, falls, all)) return memo[key] = true;
            for (u32 t : all)
                if (!seen.count(t) && !saves_lr(t) && !pushes_first(t)) seen.insert(t), todo.push_back(t);
        }
        return false;
    };
    std::vector<u32> falls, all;
    for (Range &r : safe)
        for (;;) {
            u32 more = r.hi;
            for (u32 k : keys) {
                if (!r.has(k & ~1u)) continue;
                goes_on(k, falls, all);
                for (u32 t : falls)
                    if ((t & ~1u) >= r.hi && unframed(t)) more = std::max(more, after(t & ~1u));
            }
            if (more == r.hi) break;
            r.hi = more;
        }
    for (;;) {
        std::set<u32> fresh;
        for (u32 k : keys) {
            if (!within(k)) continue;
            goes_on(k, falls, all);
            for (u32 t : all)
                if (!within(t) && !pushes_first(t) && unframed(t)) fresh.insert(t & ~1u);
        }
        if (fresh.empty()) break;
        for (u32 a : fresh) safe.push_back({a, after(a)});
    }
}

void Program::gap_candidates() {
    for (const Segment &s : img.segs) {
        if (!s.text) continue;
        bool prev_end = false;
        for (u32 off = 0; off < s.size; off += 4) {
            const u32 a = s.addr + off, at = s.slot + off / 2;
            if (marks[at] & COV) {
                const Ins *i = cache[0][at / 2];
                prev_end = i && !i->falls_through() && i->kind != B;
                continue;
            }
            u32 w;
            const bool have = img.read32(a, w);
            if (marks[at] & LIT) {
                prev_end = true;
                continue;
            }
            if (have && !(w & 3) && img.in_text(w)) marks[img.slot(w)] |= GAP;
            if (prev_end && have) marks[at] |= GAP;
            prev_end = false;
        }
    }
}

void Program::discover() {
    marks.assign(img.slots, 0);
    cache[0].assign(img.slots / 2 + 1, nullptr), cache[1].assign(img.slots, nullptr);
    find_setjmp();
    std::vector<u32> queue;
    auto add = [&](u32 key) {
        if (mark(key, FUNC)) queue.push_back(key);
    };
    add(img.entry);
    for (u32 e : extra_entries)
        if (decode(e & ~1u, e & 1)) add(e);
    for (const Segment &s : img.segs) {  // pointers into the text
        if (s.text) continue;
        for (u32 o = 0; o + 4 <= s.len; o += 4) {
            u32 v;
            memcpy(&v, s.data + o, 4);
            mark(v, CAND);
        }
        // and in tables with no padding, where a pointer can be at a halfword: only to what follows a return or a jump, as any two
        // halfwords of text or sound can look like an address
        for (u32 o = 2; o + 4 <= s.len; o += 4) {
            u32 v;
            memcpy(&v, s.data + o, 4);
            if (follows_end(v)) mark(v, CAND);
        }
    }
    // every candidate by address: a function if it decodes and runs to an end
    auto try_marked = [&](u16 bit, u32 sets) {
        for (const Segment &s : img.segs)
            for (u32 k = 0; s.text && k < (s.size + 1) / 2; k++)
                for (u32 th = 0; th < sets; th++) {
                    const u16 m = marks[s.slot + k];
                    if (!(m & bit << th) || m & (FUNC | REJ) << th) continue;
                    const u32 key = (s.addr + 2 * k) | th;
                    if (plausible_entry(key)) add(key);
                    else mark(key, REJ);
                }
    };
    bool gap_done = false;
    Walk w;
    for (;;) {
        while (!queue.empty()) {
            const u32 f = queue.back(), th = f & 1;
            queue.pop_back();
            if (!mark(f, DONE)) continue;
            explore(f, w);
            const bool covers = !gap_done && !th;
            if (covers)
                for (const Ins *i : w.list) marks[img.slot(i->addr)] |= COV;
            for (const Ins *i : w.list) {
                u32 v;
                if (i->kind == B) {  // (a branch to code that saves lr is a tail call)
                    const u32 t = i->target | th;
                    if (!is_func(t) && i->target != w.start && saves_lr(t)) add(t);
                } else if (i->kind == CALL) {
                    if (!is_func(i->target) && decode(i->target & ~1u, i->target & 1)) add(i->target);
                }
                if (i->has_lit) {
                    if (img.read32(i->lit, v)) mark(v, CAND);
                    const u32 s = covers ? img.slot(i->lit & ~3u) : ~0u;
                    if (s != ~0u) marks[s] |= LIT;
                }
                const u32 adr = i->kind == OP && !i->thumb ? i->word & 0x0FFF0000 : 0;
                if (adr == 0x028F0000 || adr == 0x024F0000) {
                    const u32 imm = ror(i->word & 0xFF, (i->word >> 8 & 15) * 2);
                    mark(i->addr + 8 + (adr == 0x028F0000 ? imm : 0u - imm), CAND);
                }
            }
        }
        for (u32 v : pc_rel_ptrs) mark(v, CAND);
        for (u32 t : rel_tables)
            for (u32 k = 0, x; img.read32(t + 4 * k, x); k++) {
                const u32 f = t + 4 * k + x;
                if (!img.in_text(f & ~1u) || (f & 3 && !(f & 1))) break;
                mark(f, CAND);
            }
        for (u32 v : extra) add(v);
        try_marked(CAND, 2);
        if (queue.empty() && !gap_done) {
            gap_done = true;
            gap_candidates();
            try_marked(GAP, 1);
        }
        if (queue.empty()) break;
    }
    keys.clear();
    for (const Segment &s : img.segs)
        for (u32 k = 0; s.text && k < (s.size + 1) / 2; k++)
            for (u32 th = 0; th < 2; th++)
                if (marks[s.slot + k] & FUNC << th) keys.push_back((s.addr + 2 * k) | th);
}

// ------------------------------------------------------------ what functions know of each other

struct Program::Facts {
    std::vector<u32> returning;  // functions it calls and then reads flags from, at once
    std::vector<u32> tails;      // where it leaves into another function
    std::vector<u32> calls;      // demand, with nothing known yet
    bool head = false, entry = false;
    u64 reads = 0, wrote = 0, saved = 0;
    std::vector<u32> called;
    std::vector<std::pair<u32, u64>> after;  // (a function it calls, scratch registers it reads right after)
};

static void unique(std::vector<u32> &v) {
    std::sort(v.begin(), v.end());
    v.erase(std::unique(v.begin(), v.end()), v.end());
}

bool Program::head_reads_flags(u32 a, u32 th) {
    u8 written = 0;
    for (int k = 0; k < 4; k++) {
        const Ins *i = decode(a, th);
        if (!i) return false;
        if (i->reads_flags() & ~written) return true;
        if (i->cond == 14) written |= i->flags_wr;
        if (written == ALL || i->kind != OP) return false;
        a += i->size;
    }
    return false;
}

void Program::demand(Walk &w, bool returns_flags, const std::vector<u32> &reading, std::vector<u32> &calls, bool &entry) {
    static thread_local std::vector<u8> lo;
    auto reads = [&](u32 k) { return std::binary_search(reading.begin(), reading.end(), k); };
    liveness(w, returns_flags, reads, lo);
    calls.clear();
    for (size_t k = 0; k < w.list.size(); k++)
        if (w.list[k]->kind == CALL && lo[k] && is_func(w.list[k]->target)) calls.push_back(w.list[k]->target);
    unique(calls);
    entry = false;
    const int s = w.at(img, w.start);
    if (s < 0) return;
    const Ins &i = *w.list[s];
    if (i.kind == CALL && reads(i.target)) entry = true;
    else if (i.kind == CALL || i.kind == ICALL) entry = cond_reads[i.cond];
    else entry = (lo[s] & ~(i.cond == 14 ? i.flags_wr : 0)) | i.reads_flags();
}

// registers a function may read or change without it meaning anything (gen.py's RESERVED, SCRATCH, LOW_THUMB)
static constexpr u64 reserved = 0xFF0 | 0xFFFF0000ull << 16, scratch = 1ull << 12 | 0xFFF0ull << 16, low_thumb = ~0xF00ull;

void Program::convention(const Walk &w, Facts &f) {
    static thread_local std::vector<u64> def;
    static thread_local std::vector<u8> seen;
    static thread_local std::vector<int> work;
    const size_t n = w.list.size();
    def.assign(n, 0), seen.assign(n, 0);
    work.clear();
    const int s = w.at(img, w.start);
    if (s >= 0) work.push_back(s), seen[s] = 1;
    while (!work.empty()) {
        const int k = work.back();
        work.pop_back();
        const Ins &i = *w.list[k];
        u64 st = def[k];
        (i.save ? f.saved : f.reads) |= i.rd & ~st;
        st |= i.wr, f.wrote |= i.wr;
        auto to = [&](u32 a) {
            const int b = w.at(img, a);
            if (b < 0) return;
            const u64 v = seen[b] ? def[b] & st : st;
            if (!seen[b] || v != def[b]) seen[b] = 1, def[b] = v, work.push_back(b);
        };
        if (i.kind == B && !(i.target != w.start && is_func(i.target | w.th))) to(i.target);
        if (i.kind == JMP && i.table >= 0)
            for (u32 t : tables[i.table])
                if ((t & 1) == w.th) to(t & ~1u);
        if (i.falls_through()) to(i.addr + i.size);
    }
    if (w.th) f.reads &= low_thumb, f.wrote &= low_thumb;
    for (const Ins *i : w.list) {
        if (i->kind != CALL || !is_func(i->target)) continue;
        f.called.push_back(i->target);
        u64 have = 0, read = 0;
        u32 a = i->link;
        for (int c = 0; c < 24; c++) {
            const int k = w.at(img, a & ~1u);
            if (k < 0 || w.list[k]->kind != OP) break;
            const Ins &x = *w.list[k];
            read |= x.rd & scratch & ~have;
            if (x.cond == 14) have |= x.wr;
            a = x.addr + x.size;
        }
        if (read) f.after.push_back({i->target, read});
    }
    unique(f.called);
}

void Program::facts(u32 key, Walk &w, Facts &f) {
    explore(key, w);
    w.sort(img);
    for (const Ins *i : w.list) {
        if (i->kind == CALL && is_func(i->target) && head_reads_flags(i->link, w.th)) f.returning.push_back(i->target);
        if (i->kind == B && i->target != w.start && is_func(i->target | w.th)) f.tails.push_back(i->target | w.th);
        const u32 next = i->addr + i->size;
        if (i->falls_through() && w.at(img, next) < 0 && is_func(next | w.th)) f.tails.push_back(next | w.th);
    }
    unique(f.returning), unique(f.tails);
    f.head = head_reads_flags(w.start, w.th);
    demand(w, false, {}, f.calls, f.entry);
    convention(w, f);
}

void Program::solve_flags(std::vector<Facts> &f, Walk &w) {
    const size_t n = keys.size();
    auto &fr = flag_returning, &fre = flag_reading;
    fr.assign(n, 0), fre.assign(n, 0);
    std::vector<std::vector<u32>> users(n), callers(n), callees(n);  // by index: the functions that leave into it; calls with live flags
    std::vector<u32> new_fr, new_fre;
    auto set = [](std::vector<u8> &v, std::vector<u32> &fresh, int k) {
        if (k >= 0 && !v[k]) v[k] = 1, fresh.push_back(k);
    };
    for (size_t k = 0; k < n; k++) {
        for (u32 t : f[k].returning) set(fr, new_fr, index(t));
        for (u32 t : f[k].tails) users[index(t)].push_back(k);
        if (f[k].head) set(fre, new_fre, k);
    }
    struct Asked {
        bool returns = false;
        std::vector<u32> reading;
    };
    std::vector<Asked> last(n);
    auto answer = [&](u32 k, const std::vector<u32> &calls, bool entry) {
        for (u32 t : calls) {
            const u32 c = index(t);
            if (std::find(callees[k].begin(), callees[k].end(), c) == callees[k].end()) callees[k].push_back(c), callers[c].push_back(k);
            set(fr, new_fr, c);
        }
        if (entry) set(fre, new_fre, k);
    };
    for (size_t k = 0; k < n; k++) answer(k, f[k].calls, f[k].entry);
    for (;;) {
        // what a flag-returning function leaves into returns flags on its behalf
        for (size_t j = 0; j < new_fr.size(); j++)
            for (u32 t : f[new_fr[j]].tails) set(fr, new_fr, index(t));
        std::vector<u32> again = new_fr;
        for (u32 t : new_fre) {
            again.insert(again.end(), users[t].begin(), users[t].end());
            again.insert(again.end(), callers[t].begin(), callers[t].end());
        }
        unique(again);
        new_fr.clear(), new_fre.clear();
        std::vector<std::pair<u32, Asked>> jobs;
        for (u32 k : again) {
            Asked a;
            a.returns = fr[k];
            for (u32 t : f[k].tails)
                if (fre[index(t)]) a.reading.push_back(t);
            for (u32 c : callees[k])
                if (fre[c]) a.reading.push_back(keys[c]);
            unique(a.reading);
            if (a.returns != last[k].returns || a.reading != last[k].reading) jobs.push_back({k, std::move(a)});
        }
        if (jobs.empty()) break;
        for (auto &[k, a] : jobs) {
            std::vector<u32> calls;
            bool entry;
            explore(keys[k], w);
            w.sort(img);
            demand(w, a.returns, a.reading, calls, entry);
            answer(k, calls, entry);
            last[k] = std::move(a);
        }
    }
}

void Program::solve_convention(const std::vector<Facts> &f) {
    const size_t n = keys.size();
    std::vector<u64> in(n), out(n), wrote(n), after(n);
    std::vector<u8> called(n), queued(n);
    std::vector<std::vector<u32>> users(n);
    std::vector<u32> work;
    for (size_t k = 0; k < n; k++) {
        in[k] = f[k].reads & reserved, out[k] = f[k].wrote & ~f[k].saved & reserved, wrote[k] = f[k].wrote;
        for (u32 t : f[k].called) called[index(t)] = 1;
        for (const auto &[t, read] : f[k].after) after[index(t)] |= read;
        for (u32 t : f[k].tails) users[index(t)].push_back(k);
        if (!f[k].tails.empty()) work.push_back(k), queued[k] = 1;
    }
    while (!work.empty()) {  // what a function leaves into reads, returns and writes on its behalf
        const u32 k = work.back();
        work.pop_back(), queued[k] = 0;
        u64 ni = in[k], no = out[k], nw = wrote[k];
        for (u32 t : f[k].tails) {
            const int j = index(t);
            ni |= in[j] & ~f[k].wrote & ~f[k].saved, no |= out[j] & ~f[k].saved, nw |= wrote[j];
        }
        if (ni == in[k] && no == out[k] && nw == wrote[k]) continue;
        in[k] = ni, out[k] = no, wrote[k] = nw;
        for (u32 u : users[k])
            if (!queued[u]) queued[u] = 1, work.push_back(u);
    }
    custom_in.assign(n, 0), custom_out.assign(n, 0);
    for (size_t k = 0; k < n; k++) {
        if (called[k]) custom_in[k] = in[k], custom_out[k] = out[k];
        custom_out[k] |= after[k] & wrote[k];  // (results in scratch registers)
        if (custom_out[k]) work.push_back(k);
    }
    while (!work.empty()) {  // and what they leave into returns the same
        const u32 k = work.back();
        work.pop_back();
        for (u32 t : f[k].tails) {
            const int j = index(t);
            if (custom_out[k] & ~custom_out[j]) custom_out[j] |= custom_out[k], work.push_back(j);
        }
    }
}

void Program::solve() {
    Walk w;
    std::vector<Facts> f(keys.size());
    for (size_t k = 0; k < keys.size(); k++) facts(keys[k], w, f[k]);
    solve_flags(f, w);
    solve_convention(f);
}

}  // namespace translator
#endif
