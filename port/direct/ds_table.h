// What opens the first 2 KB of a DS card's program ("secure area"): a table that is Nintendo's and isn't here. It is looked for, by its SHA-256,
// in the files of the keys folder. A 3DS has it (its ARM11 boot ROM leaves it in the ARM9's memory: boot11.bin, or itcm.mem, both in GodMode9's
// drive M), and so do the BIOS of a DS and of a DSi (bios7.bin). Any name will do.
#pragma once
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include "crypto.h"

namespace direct {

constexpr size_t k_ds_table = 0x1048;

// empty: no file has it
inline std::vector<uint8_t> ds_card_table(const std::string &folder) {
    static const Hash whole = {{0xbe, 0xdd, 0x20, 0xbd, 0x7f, 0x9c, 0xac, 0x74, 0x2a, 0xd7, 0x60, 0xe2, 0x44, 0x8d, 0x40, 0x43,
                                0xe0, 0xd3, 0x71, 0x21, 0xb6, 0x7a, 0x1b, 0xe3, 0xa6, 0xb8, 0xaf, 0xbb, 0x8a, 0x34, 0xf0, 0x8e}};
    static const uint8_t start[8] = {0x9f, 0xb5, 0xf4, 0x78, 0x69, 0x2a, 0x1d, 0x93};  // (of its first 16 bytes')
    std::vector<std::pair<long long, std::string>> files;
    if (DIR *const d = opendir(folder.c_str())) {
        while (const dirent *e = readdir(d)) {
            struct stat s = {};
            const std::string f = folder + "/" + e->d_name;
            if (e->d_name[0] != '.' && !stat(f.c_str(), &s)) files.push_back({(long long)s.st_size, f});
        }
        closedir(d);
    }
    std::sort(files.begin(), files.end());  // (the ones that have it are small: 16 to 64 KB)
    for (const auto &[size, name] : files) {
        FILE *const f = size >= (long long)k_ds_table ? fopen(name.c_str(), "rb") : nullptr;
        if (!f) continue;
        std::vector<uint8_t> b((size_t)std::min(size, 1ll << 20));
        b.resize(fread(b.data(), 1, b.size(), f));
        fclose(f);
        for (size_t at = 0; at + k_ds_table <= b.size(); at += 4)
            if (!memcmp(sha256(&b[at], 16).b, start, 8) && sha256(&b[at], k_ds_table) == whole) return {b.begin() + at, b.begin() + at + k_ds_table};
    }
    return {};
}

}  // namespace direct
