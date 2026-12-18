// IPS (and IPS32) and BPS patches, for the mods on the card: RomFS files (services/fs.cpp) and the game's data (loader.cpp)
#pragma once
#include <string>
#include <vector>

#include "cpu.h"

namespace patch {
bool known(const std::string &path);  // a name that ends in .ips or .bps
// data with the patch applied, by what the patch says it is. Returns what is wrong, or "" (data is then the new one)
std::string apply(std::vector<u8> &data, const std::vector<u8> &p);
u32 crc32(const u8 *p, size_t n);
}  // namespace patch
