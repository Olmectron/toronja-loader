#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "wide.h"

#include <cstdio>
#include <cstring>
#include <set>

#include "../translator/translate.h"
#include "crypto.h"

namespace direct {
namespace {

#include "wide_patches.h"

constexpr u32 k_base = 0x100000;  // where a game's code.bin is loaded: the patches have addresses
constexpr u32 k_around = 32;      // bytes each side of a change that the checksum covers

// zlib's crc32, carried on from crc
u32 crc32(u32 crc, const u8 *d, size_t n) {
    crc = ~crc;
    for (size_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int k = 0; k < 8; k++) crc = crc >> 1 ^ (crc & 1 ? 0xEDB88320u : 0);
    }
    return ~crc;
}

// the entries' name for a game: tools/switch/wide.py's game_key
std::string key_of(u64 id) {
    char text[32];
    snprintf(text, sizeof text, "3ds-nx %016llx", (unsigned long long)id);
    Sha256 h;
    h.add(text, strlen(text));
    const Hash r = h.end();
    std::string s;
    for (int i = 0; i < 8; i++) s += "0123456789abcdef"[r.b[i] >> 4], s += "0123456789abcdef"[r.b[i] & 15];
    return s;
}

// the code beside every change, the changed words themselves left out: wide.py's around
u32 around(const Bytes &code, const WidePatch &p) {
    std::set<u32> skip;
    for (int i = 0; i < p.count; i++)
        for (u32 k = 0; k < 4; k++) skip.insert(p.words[i].at - k_base + k);
    u32 crc = 0;
    for (int i = 0; i < p.count; i++) {
        const u32 at = p.words[i].at - k_base;
        Bytes part;
        for (u32 j = at < k_around ? 0 : at - k_around; j < at + 4 + k_around && j < code.size(); j++)
            if (!skip.count(j)) part.push_back(code[j]);
        crc = crc32(crc, part.data(), part.size());
    }
    return crc;
}

bool fits(const Bytes &code, const WidePatch &p) {
    for (int i = 0; i < p.count; i++) {
        const u32 a = p.words[i].at;
        if (a < k_base || (u64)a - k_base + 4 > code.size() || r32(&code[a - k_base]) != p.words[i].was) return false;
    }
    return around(code, p) == p.around;
}

}  // namespace

bool wide_known(u64 id) {
    const std::string key = key_of(id);
    for (const WidePatch &p : k_wide_patches)
        if (key == p.game) return true;
    return false;
}

bool wide_patch(u64 id, Bytes &code, std::vector<WideChange> &words, bool &live) {
    const std::string key = key_of(id);
    words.clear();
    for (const WidePatch &p : k_wide_patches) {
        if (key != p.game || !fits(code, p)) continue;
        live = true;
        for (int i = 0; i < p.count; i++) {
            const WideWord &w = p.words[i];
            words.push_back({w.at, w.was, w.now});
            // (a word that looks like an instruction on either side has to be one the translator makes both ways; a number, such as
            // 1.667 or 400.0, doesn't look like one)
            if ((w.was >> 28 == 14 || w.now >> 28 == 14) && !(translator::switchable(w.was) && translator::switchable(w.now))) live = false;
        }
        if (live) return true;
        for (const WideChange &w : words) {
            const u32 at = w.at - k_base, v = w.now;
            code[at] = (u8)v, code[at + 1] = (u8)(v >> 8), code[at + 2] = (u8)(v >> 16), code[at + 3] = (u8)(v >> 24);
        }
        return true;
    }
    return false;
}

}  // namespace direct
#endif
