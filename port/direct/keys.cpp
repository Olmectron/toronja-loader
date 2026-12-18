#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "dump.h"

#include <dirent.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

namespace direct {
namespace {

constexpr u8 hex(char c) { return (u8)(c <= '9' ? c - '0' : c - 'a' + 10); }
bool is(const Hash &h, const char *text) {
    for (int i = 0; i < 32; i++)
        if (h.b[i] != (hex(text[i * 2]) << 4 | hex(text[i * 2 + 1]))) return false;
    return true;
}

// how each key is told (never the keys themselves)
struct Known {
    int slot;  // its keyslot's KeyX; under 0, the common key's KeyY -1 - slot
    const char *sha256;
};
const Known k_known[] = {
    {0x18, "76c76b655db85219c5d35d517ffaf7a43ebad66e31fbdd5743925937a893ccfc"}, {0x1B, "9a201e7c3737f3722e5b578d11837f197ca65bf52625b2690693e4165352c6bb"},
    {0x25, "7e878dde92938e4c717dd53d1ea35a75633f5130d8cfd7c76c8f4a8fb87050cd"}, {-1, "0a1c7b55860589b0edd8874b5055e34716a2cde25bad1248bbbbeed1b340b1b8"},
    {-2, "2112f450786dce6439fdb871147441f469b6c470a4b15f7dfde8cce4c462825b"},   {-3, "f7121aca6361c09c10bb628d69852308cb81db229efdc1abf57ba38eda645674"},
    {-4, "d8cf957d88466c7c42507ca553d23734650e34323a5880767eb53a07eb5e00fd"},   {-5, "757164463bdaec7157958517df9b1dc7f36a8722097060d948cc01ff720fee56"},
    {-6, "a45b06c337b7516df7a7cd87c21d5ffc22a4aab648102b987e00d5c248396cf8"}};

// the generator's constant, part of the hardware's algorithm
const Key k_c = {{0x1F, 0xF9, 0xE9, 0xAA, 0xC5, 0xFE, 0x04, 0x08, 0x02, 0x45, 0x91, 0xDC, 0x5D, 0x52, 0x76, 0x8A}};

Key rol(const Key &k, int n) {
    Key r;
    for (int i = 0; i < 16; i++) r.b[i] = (u8)(k.b[(i + n / 8) % 16] << n % 8 | k.b[(i + n / 8 + 1) % 16] >> (8 - n % 8));
    return r;
}

}  // namespace

Key Keys::normal(const Key &x, const Key &y) {
    Key k = rol(x, 2);
    int carry = 0;
    for (int i = 15; i >= 0; i--) carry += (k.b[i] ^ y.b[i]) + k_c.b[i], k.b[i] = (u8)carry, carry >>= 8;
    return rol(k, 87);
}

void Keys::look(const std::vector<u8> &f, const std::string &name) {
    const size_t n = f.size();
    // a seed alone, its file named by its title id
    if (n == 16) {
        char *end;
        const u64 id = strtoull(name.substr(0, 16).c_str(), &end, 16);
        if (!*end && id >> 48 == 4) memcpy(seeds[id].b, f.data(), 16);
        return;
    }
    // boot9.bin: the boot ROM, whole or its protected half
    if (n == 0x10000 || n == 0x8000) {
        const Hash h = sha256(f.data(), n);
        const bool whole = is(h, "2f88744feed717856386400a44bba4b9ca62e76a32c715d4f309c399bf28166f");
        const bool half = is(h, "7331f7edece3dd33f2ab4bd0b3a5d607229fd19212c10b734cedcaf78c1a7b98");
        if (whole || half) {
            const u8 *k = &f[whole ? 0xD9D0 : 0x59D0];
            for (int s = 0x2C; s < 0x40; s++) memcpy(x[s].b, k + 16 * (s < 0x3C ? (s - 0x2C) / 4 : s - 0x38), 16), has_x[s] = true;
            return;
        }
    }
    // seeddb.bin: a count, then title id, seed and 8 zeros
    if (n >= 48 && n % 32 == 16) {
        u32 count;
        memcpy(&count, &f[0], 4);
        if (count == n / 32 && !memcmp(&f[4], "\0\0\0\0\0\0\0\0\0\0\0", 12)) {
            for (u32 k = 0; k < count; k++) {
                u64 id;
                memcpy(&id, &f[16 + 32 * k], 8);
                if (id >> 48 == 4) memcpy(seeds[id].b, &f[24 + 32 * k], 16);
            }
            return;
        }
    }
    const auto try_key = [&](const Key &k) {
        const Hash h = sha256(k.b, 16);
        for (const Known &w : k_known)
            if (is(h, w.sha256)) w.slot < 0 ? (common_y[-1 - w.slot] = k, has_common[-1 - w.slot] = true) : (x[w.slot] = k, has_x[w.slot] = true);
    };
    for (size_t at = 0; at + 32 <= n; at += 4) {
        Key k;
        const u8 *p = &f[at];
        // an entry of aeskeydb.bin: keyslot, kind, its name (none), units, whether it is encrypted (with keyslot 0x2C)
        if (p[1] == 'X' && (p[0] == 0x18 || p[0] == 0x1B || p[0] == 0x25) && !memcmp(p + 2, "\0\0\0\0\0\0\0\0\0\0\0", 12) && p[15] < 2) {
            memcpy(k.b, p + 16, 16);
            if (p[15] && has_x[0x2C]) {
                Key ctr;
                memcpy(ctr.b, p, 12);
                aes_ctr(normal(x[0x2C], Key{}), ctr, 0, k.b, 16);
            }
            try_key(k);
        }
        // or one in the program's own data, as it is. (Most places can't be one: too many bytes alike)
        u64 a, b;
        memcpy(&a, p, 8), memcpy(&b, p + 8, 8);
        if (!a || !b || a == b) continue;
        memcpy(k.b, p, 16);
        int zeros = 0;
        for (u8 v : k.b) zeros += !v;
        if (zeros < 4) try_key(k);
    }
}

void Keys::load(const std::string &folder) {
    std::vector<std::pair<std::string, std::vector<u8>>> files;
    if (DIR *d = opendir(folder.c_str())) {
        while (const dirent *e = readdir(d)) {
            if (e->d_name[0] == '.') continue;
            FILE *f = fopen((folder + "/" + e->d_name).c_str(), "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            const long n = ftell(f);
            if (n > 0 && n <= 8 << 20) {
                std::vector<u8> v((size_t)n);
                rewind(f);
                if (fread(v.data(), 1, v.size(), f) == v.size()) files.push_back({e->d_name, std::move(v)});
            }
            fclose(f);
        }
        closedir(d);
    }
#ifdef DIRECT_PC
    if (const char *more = getenv("KEY_FILES")) {  // (the tests': files where they are, separated by ';')
        const std::string list = more;
        for (size_t s = 0; s < list.size();) {
            const size_t e = std::min(list.find(';', s), list.size());
            const std::string path = list.substr(s, e - s);
            files.push_back({path.substr(path.rfind('/') + 1), {}});
            if (File f(path); f.f)
                for (int c; (c = fgetc(f.f)) != EOF;) files.back().second.push_back((u8)c);
            s = e + 1;
        }
    }
#endif
    for (int pass = 0; pass < 2; pass++)  // (the boot ROM's keys first: the others may need one)
        for (const auto &[name, f] : files)
            if ((f.size() == 0x10000 || f.size() == 0x8000) == !pass) look(f, name);
}

std::string Keys::missing() const {
    std::string s;
    if (!has_x[0x2C]) s += "boot9.bin";
    if (!has_x[0x25] || !has_common[0]) s += std::string(s.empty() ? "" : ", ") + "GodMode9's own (GodMode9.firm, or arm9.mem and aeskeydb.bin)";
    return s;
}

}  // namespace direct
#endif
