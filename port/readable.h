// Whether the menus can write a game's name: their letters are Latin ones (ui::plain_name), and of a title in Japanese, say, a
// lone "2" or "DS" would be left. Its file's name is shown in its place.
#pragma once
#include <string>

inline bool readable(const std::string &name) {
    bool some = false;
    for (size_t i = 0; i < name.size(); i++) {
        // (UTF-8's first bytes: Greek, Cyrillic and on, kana, the Chinese characters, hangul; not the signs at U+2000, U+3000 and U+FF00)
        const unsigned char u = (unsigned char)name[i], next = i + 1 < name.size() ? (unsigned char)name[i + 1] : 0;
        if ((u >= 0xCD && u <= 0xE1) || (u == 0xE3 && next > 0x80) || (u >= 0xE4 && u <= 0xED)) return false;
        some |= (u >= '0' && u <= '9') || ((u | 32) >= 'a' && (u | 32) <= 'z') || u == 0xC3;
    }
    return some;
}
