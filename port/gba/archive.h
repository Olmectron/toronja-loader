// A game's image out of a .zip or .7z file
#pragma once
#include "common.h"

namespace gbx {

bool is_archive(const std::string &file);
// the first game in it: its name (nothing read but the archive's lists), and its bytes, checked against the sum the archive has of them
std::string archive_name(const std::string &path, u32 *sum = nullptr);  // sum: its CRC-32, 0 if the archive doesn't say
bool archive_read(const std::string &path, std::vector<u8> &out, std::string *err);

}  // namespace gbx
