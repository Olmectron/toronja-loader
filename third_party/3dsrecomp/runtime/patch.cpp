// IPS, IPS32 and BPS patches (patch.h), as the tool's builder/mods.py applies them
#include "patch.h"

#include <cstring>

namespace patch {
constexpr size_t k_most = 256u << 20;  // bytes a patched file may come to

bool known(const std::string &path) {
    if (path.size() < 4) return false;
    std::string e = path.substr(path.size() - 4);
    for (char &c : e) c = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return e == ".ips" || e == ".bps";
}

u32 crc32(const u8 *p, size_t n) {
    static u32 table[256];
    if (!table[1])
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ c >> 1 : c >> 1;
            table[i] = c;
        }
    u32 c = ~0u;
    for (size_t i = 0; i < n; i++) c = table[(c ^ p[i]) & 0xFF] ^ c >> 8;
    return ~c;
}

static std::string ips(std::vector<u8> &data, const std::vector<u8> &p) {
    const bool wide = !memcmp(p.data(), "IPS32", 5);
    const size_t w = wide ? 4 : 3;
    const char *end = wide ? "EEOF" : "EOF";
    std::vector<u8> out = data;
    size_t at = 5;
    for (;;) {
        if (at + w > p.size()) return "the patch ends early";
        if (!memcmp(&p[at], end, w)) break;
        if (at + w + 2 > p.size()) return "the patch ends early";
        size_t off = 0;
        for (size_t i = 0; i < w; i++) off = off << 8 | p[at + i];
        size_t n = (size_t)p[at + w] << 8 | p[at + w + 1];
        at += w + 2;
        const bool run = !n;  // (one byte, over and over)
        if (run) {
            if (at + 3 > p.size()) return "the patch ends early";
            n = (size_t)p[at] << 8 | p[at + 1];
            at += 2;
        } else if (at + n > p.size()) {
            return "the patch ends early";
        }
        if (off + n > k_most) return "the patch makes the file too large";
        if (off + n > out.size()) out.resize(off + n);
        if (run) memset(out.data() + off, p[at], n);
        else if (n) memcpy(out.data() + off, &p[at], n);
        at += run ? 1 : n;
    }
    data.swap(out);
    return "";
}

static std::string bps(std::vector<u8> &data, const std::vector<u8> &p) {
    if (p.size() < 19) return "the patch ends early";
    auto word = [&](size_t o) { return (u32)(p[o] | p[o + 1] << 8 | p[o + 2] << 16) | (u32)p[o + 3] << 24; };
    const size_t end = p.size() - 12;
    if (crc32(p.data(), p.size() - 4) != word(end + 8)) return "the patch is damaged (its checksum is wrong)";
    if (crc32(data.data(), data.size()) != word(end)) return "the patch was made for another version of the file";
    size_t at = 4;
    bool ok = true;
    auto num = [&]() -> u64 {
        u64 v = 0, shift = 1;
        for (;;) {
            if (at >= end || shift >> 56) return ok = false, 0;
            const u8 b = p[at++];
            v += (b & 0x7F) * shift;
            if (b & 0x80) return v;
            shift <<= 7;
            v += shift;
        }
    };
    num();
    const u64 size = num(), meta = num();
    if (!ok || size > k_most || meta > end - at) return "the patch can't be read";
    at += (size_t)meta;
    std::vector<u8> out((size_t)size);
    u64 o = 0, src = 0, dst = 0;  // (src and dst wrap below zero: the checks under see it as past the end)
    while (at < end) {
        const u64 d = num(), n = (d >> 2) + 1;
        if (!ok || n > size - o) return "the patch can't be read";
        if ((d & 3) == 0) {
            if (o + n > data.size()) return "the patch can't be read";
            memcpy(&out[o], &data[o], n);
        } else if ((d & 3) == 1) {
            if (n > end - at) return "the patch can't be read";
            memcpy(&out[o], &p[at], n);
            at += (size_t)n;
        } else {
            const u64 r = num(), by = r >> 1;
            u64 &from = (d & 3) == 2 ? src : dst;
            from = r & 1 ? from - by : from + by;
            if (!ok) return "the patch can't be read";
            if ((d & 3) == 2) {
                if (from > data.size() || n > data.size() - from) return "the patch can't be read";
                memcpy(&out[o], &data[from], n);
            } else {
                if (from >= o) return "the patch can't be read";
                for (u64 i = 0; i < n; i++) out[o + i] = out[from + i];  // (it may read what it writes)
            }
            from += n;
        }
        o += n;
    }
    if (crc32(out.data(), out.size()) != word(end + 4)) return "the patch didn't make what it should have";
    data.swap(out);
    return "";
}

std::string apply(std::vector<u8> &data, const std::vector<u8> &p) {
    if (p.size() >= 8 && (!memcmp(p.data(), "PATCH", 5) || !memcmp(p.data(), "IPS32", 5))) return ips(data, p);
    if (p.size() >= 4 && !memcmp(p.data(), "BPS1", 4)) return bps(data, p);
    return "not an IPS or BPS patch";
}
}  // namespace patch
