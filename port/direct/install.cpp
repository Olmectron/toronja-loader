#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#define _FILE_OFFSET_BITS 64
#include "install.h"

#include <algorithm>

namespace direct {
namespace {

constexpr size_t k_piece = 4u << 20;

struct Writer {
    File f;
    std::string path, part;
    u64 at = 0;
    bool kept = false;
    explicit Writer(const std::string &p) : f(p + ".part", "wb+"), path(p), part(p + ".part") {
        if (f.f) setvbuf(f.f, nullptr, _IONBF, 0);
    }
    ~Writer() {
        if (f.f) fclose(f.f), f.f = nullptr;
        if (!kept) remove(part.c_str());
    }
    bool put(const void *d, size_t n) { return f.f && (at += n, fwrite(d, 1, n, f.f) == n); }
    bool put_at(u64 to, const void *d, size_t n) { return f.f && !fseeko(f.f, (off_t)to, SEEK_SET) && fwrite(d, 1, n, f.f) == n && !fseeko(f.f, (off_t)at, SEEK_SET); }
    bool keep() {
        bool ok = f.f && !fflush(f.f);
        if (f.f) ok &= !fclose(f.f), f.f = nullptr;
        if (!ok) return false;
        remove(path.c_str());
        return kept = !rename(part.c_str(), path.c_str());
    }
};

// one program or content, decrypted, after what is written already. `was`: the hash of it as it came in the CIA; `is`: as written
bool copy_content(const Dump &d, size_t n, const Keys &keys, Writer &w, u64 &done, u64 total, const Progress &progress, Hash *was, Hash &is, std::string &why) {
    Ncch c;
    if (!d.content(n, &keys, c, why)) return false;
    const SourcePtr raw = was ? d.raw(n, &keys, why) : nullptr;
    if (was && !raw) return false;
    Sha256 in, out;
    Bytes b, r;
    for (u64 at = 0; at < c.src->size;) {
        const size_t m = (size_t)std::min<u64>(k_piece, c.src->size - at);
        if (was) {
            if (!raw->read(at, r, m)) return why = "it can't be read", false;
            in.add(r.data(), m);
            b = r;
            c.decrypt(at, b.data(), m);
        } else if (!c.src->read(at, b, m)) {
            return why = "it can't be read", false;
        }
        out.add(b.data(), m);
        if (!w.put(b.data(), m)) return why = "it can't be written: is the " ITS_DISK " full?", false;
        at += m, done += m;
        if (progress && !progress(done, total)) return why = "stopped", false;
    }
    if (was) *was = in.end();
    is = out.end();
    return true;
}

u64 up64(u64 v) { return (v + 63) & ~63ull; }

void wb16(u8 *p, u32 v) { p[0] = (u8)(v >> 8), p[1] = (u8)v; }

}  // namespace

std::string file_name(const std::string &name) {
    std::string s;
    for (size_t k = 0; k < name.size(); k++) {
        const u8 c = name[k];
        if (c >= 0x80) {
            // (the accented letters of titles, the Latin ones: U+00C0 to U+00FF)
            static const char k_plain[] = "AAAAAAACEEEEIIIIDNOOOOOxOUUUUYTsaaaaaaaceeeeiiiidnooooo-ouuuuyty";
            if (c == 0xC3 && k + 1 < name.size()) s += k_plain[(u8)name[++k] & 63];
            else while (k + 1 < name.size() && ((u8)name[k + 1] & 0xC0) == 0x80) k++;
            continue;
        }
        s += c < 0x20 || strchr("<>\"/\\|?*", c) ? ' ' : c == ':' ? '-' : (char)c;
    }
    std::string t;
    for (char c : s)
        if (c != ' ' || (!t.empty() && t.back() != ' ')) t += c;
    while (!t.empty() && (t.back() == ' ' || t.back() == '.')) t.pop_back();
    if (t.size() > 80) t.resize(80);
    return t.empty() ? "game" : t;
}

u64 installed_size(const Dump &d) {
    if (d.kind == Kind::game || d.kind == Kind::demo) {
        size_t n = 0;
        while (n < d.contents.size() && !d.contents[n].present) n++;
        return 0x4000 + (d.cia ? d.contents[n].size : d.partitions[1]);
    }
    return d.size + (1 << 20);
}

std::string taken_out(const Dump &d, const std::string &name, const std::string &folder) {
    return folder + "/" + file_name(name) + (d.inside == Inside::gba ? ".gba" : ".nds");
}

static bool take_out(const Dump &d, const Keys &keys, const Progress &progress, Installed &o, std::string &why) {
    Writer w(o.path);
    if (!w.f.f) return why = o.path + " can't be written", false;
    const char *const full = "it can't be written: is the " ITS_DISK " full?";
    if (d.inside == Inside::gba) {
        Ncch n;
        Bytes ex, code, plain;
        if (!d.program(&keys, n, why) || !n.exheader(ex, why) || !n.exefs(".code", code, why)) return false;
        if (ex[0x0D] & 1) {
            if (!unpack_code(code, plain)) return why = "its program is damaged", false;
            code.swap(plain);
        }
        const size_t rom = code.size() & ~(size_t)0xFFFFF;  // (whole megabytes; what comes after says how the 3DS runs it)
        for (size_t at = 0; at < rom; at += k_piece) {
            if (!w.put(&code[at], std::min(k_piece, rom - at))) return why = full, false;
            if (progress && !progress(at, rom)) return why = "stopped", false;
        }
        return w.keep() || (why = full, false);
    }
    const Content &c = d.contents[d.first_content()];
    const SourcePtr s = d.raw(d.first_content(), &keys, why);
    if (!s) return false;
    Sha256 all;
    Bytes b;
    for (u64 at = 0; at < s->size; at += b.size()) {
        if (!s->read(at, b, (size_t)std::min<u64>(k_piece, s->size - at))) return why = "it can't be read", false;
        all.add(b.data(), b.size());
        if (!w.put(b.data(), b.size())) return why = full, false;
        if (progress && !progress(at, s->size)) return why = "stopped", false;
    }
    o.checked = !memcmp(all.end().b, c.hash, 32);
    return w.keep() || (why = full, false);
}

bool install(const Dump &d, const Keys &keys, const std::string &name, const std::string &folder, const Progress &progress, Installed &o, std::string &why) {
    const bool game = d.kind == Kind::game || d.kind == Kind::demo;
    const u64 total = installed_size(d);
    if (total >= 0xFFFFFFFFull) return why = "it is larger than the 4 GB a file can have on " THE_CARD, false;
    if (!make_dirs(folder)) return why = folder + " can't be made", false;
    if (d.inside != Inside::ctr) return o.path = taken_out(d, name, folder), o.checked = true, take_out(d, keys, progress, o, why);
    char tail[64];
    if (game) snprintf(tail, sizeof tail, " [%s].3ds", hex16(d.title_id).c_str());
    else snprintf(tail, sizeof tail, " [%s] (%s v%u).cia", hex16(d.title_id).c_str(), d.kind == Kind::update ? "update" : "DLC", d.version);
    o.path = folder + "/" + file_name(name) + tail, o.checked = true;
    if (o.path == d.path) return why = "it is that file already", false;
    Writer w(o.path);
    if (!w.f.f) return why = o.path + " can't be written", false;
    u64 done = 0;
    Hash was, is;

    if (game) {
        // a card's image with one partition
        size_t n = 0;
        while (d.cia && n < d.contents.size() && !d.contents[n].present) n++;
        const u64 size = d.cia ? d.contents[n].size : d.partitions[1];
        Bytes h(0x4000);
        memcpy(&h[0x100], "NCSD", 4);
        w32(&h[0x104], (u32)((0x4000 + size + 0x1FF) / 0x200));
        w64(&h[0x108], d.title_id);
        w32(&h[0x120], 0x4000 / 0x200), w32(&h[0x124], (u32)(size / 0x200));
        h[0x18D] = 1;                    // (a card, its sectors of 0x200 bytes)
        w64(&h[0x190], d.title_id);
        memset(&h[0x1200], 0xFF, 0x2E00);
        if (!w.put(h.data(), h.size())) return why = "it can't be written: is the " ITS_DISK " full?", false;
        if (!copy_content(d, n, keys, w, done, total, progress, d.cia ? &was : nullptr, is, why)) return false;
        o.checked = !d.cia || !memcmp(was.b, d.contents[n].hash, 32);
    } else {
        // the CIA with its list of contents saying what they are now
        if (!d.cia) return why = "an update or add-on content comes as a .cia", false;
        File f(d.path);
        u8 h[0x2020];
        const auto read = [&](u64 at, void *to, size_t n) { return f.f && !fseeko(f.f, (off_t)at, SEEK_SET) && fread(to, 1, n, f.f) == n; };
        if (!read(0, h, sizeof h)) return why = "it can't be read", false;
        const u64 cert = up64(0x2020), tik = cert + up64(r32(h + 8)), tmd = tik + up64(r32(h + 12)), first = tmd + up64(r32(h + 16));
        w32(h + 20, 0);  // (no meta data: nothing here reads it)
        if (first > 8u << 20) return why = "its header is damaged", false;
        Bytes b((size_t)first);
        if (!read(0, b.data(), b.size())) return why = "it can't be read", false;
        memcpy(b.data(), h, sizeof h);
        static const u32 k_sizes[6] = {0x240, 0x140, 0x80, 0x240, 0x140, 0x80};
        u8 *const m = &b[(size_t)tmd + k_sizes[(b32(&b[(size_t)tmd]) - 0x10000) % 6]], *const infos = m + 0xC4, *const list = infos + 64 * 36;
        u64 sizes = 0;
        for (const Content &c : d.contents) sizes += c.present ? c.size : 0;
        w64(h + 24, sizes), memcpy(b.data(), h, sizeof h);
        if (!w.put(b.data(), b.size())) return why = "it can't be written: is the " ITS_DISK " full?", false;
        for (size_t n = 0; n < d.contents.size(); n++) {
            const Content &c = d.contents[n];
            wb16(list + 0x30 * n + 6, c.type & ~1u);
            if (!c.present) continue;
            if (!copy_content(d, n, keys, w, done, total, progress, &was, is, why)) return false;
            o.checked &= !memcmp(was.b, c.hash, 32);
            memcpy(list + 0x30 * n + 16, is.b, 32);
            static const u8 zero[64] = {};
            if (const u64 pad = up64(w.at) - w.at; pad && !w.put(zero, (size_t)pad)) return why = "it can't be written: is the " ITS_DISK " full?", false;
        }
        for (int k = 0; k < 64; k++) {  // (each hash of a run of the list, then the hash of these)
            u8 *const i = infos + 36 * k;
            const u32 from = b16(i), n = b16(i + 2);
            if (n && from + n <= d.contents.size()) memcpy(i + 4, sha256(list + 0x30 * from, 0x30 * n).b, 32);
        }
        memcpy(m + 0xA4, sha256(infos, 64 * 36).b, 32);
        if (!w.put_at(tmd, &b[(size_t)tmd], (size_t)(first - tmd))) return why = "it can't be written: is the " ITS_DISK " full?", false;
    }
    if (!w.keep()) return why = "it can't be written: is the " ITS_DISK " full?", false;
    // read back as any other file: what is there now must open with no keys
    Dump now;
    if (!now.open(o.path, nullptr, why) || now.encrypted) {
        remove(o.path.c_str());
        return why = "the copy can't be read back: " + (why.empty() ? std::string("it is still encrypted") : why), false;
    }
    return true;
}

}  // namespace direct
#endif
