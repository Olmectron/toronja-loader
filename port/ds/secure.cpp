// A card has the first 2 KB of its program encrypted (its "secure area"), and a DS's own start-up takes that off with a table in the console's
// BIOS. Most files of games come with it taken off; one that is just as its card has it, and a DSi's game as its shop gives it, gave white
// screens. The table is Nintendo's and isn't here: it is taken from the user's own files (direct/ds_table.h). The layout and the cipher
// (Blowfish, with the game's code for a key) are GBATEK's.
#ifdef DS_SEAT  // (a second DS has the first one's card)
#include "ds.h"
namespace ds {
bool open_secure_area(Rom &, std::string *) { return true; }
}
#else
#include <cstring>

#ifdef RECOMP_UNIVERSAL
#include "../direct/crypto.h"
#else  // (here the DS's part is apart from the rest of the program, or alone)
#define DIRECT_PC
#include "../direct/crypto.cpp"
#endif
#include "../direct/ds_table.h"
#include "ds.h"

namespace ds {
std::string keys_folder;

namespace {

constexpr u32 WORDS = 0x412, AT = 0x4000, SIZE = 0x800;

u32 word(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
void put(u8 *p, u32 v) { for (int k = 0; k < 4; k++) p[k] = (u8)(v >> 8 * k); }

u32 crc16(const u8 *p, size_t n) {
    u32 c = 0xffff;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (c & 1 ? 0xa001 : 0);
    }
    return c;
}

struct Cipher {
    u32 t[WORDS], code[3];
    u32 mix(u32 v) const { return ((t[0x12 + (v >> 24)] + t[0x112 + (v >> 16 & 255)]) ^ t[0x212 + (v >> 8 & 255)]) + t[0x312 + (v & 255)]; }
    void enc(u32 *p) const {
        u32 y = p[0], x = p[1];
        for (int i = 0; i < 16; i++) {
            const u32 z = t[i] ^ x;
            x = mix(z) ^ y, y = z;
        }
        p[0] = x ^ t[16], p[1] = y ^ t[17];
    }
    void dec(u32 *p) const {
        u32 y = p[0], x = p[1];
        for (int i = 17; i >= 2; i--) {
            const u32 z = t[i] ^ x;
            x = mix(z) ^ y, y = z;
        }
        p[0] = x ^ t[1], p[1] = y ^ t[0];
    }
    void apply() {
        enc(code + 1), enc(code);
        u32 s[2] = {};
        for (int i = 0; i < 18; i++) t[i] ^= __builtin_bswap32(code[i % 2]);
        for (u32 i = 0; i < WORDS; i += 2) enc(s), t[i] = s[1], t[i + 1] = s[0];
    }
    Cipher(const std::vector<u8> &table, u32 game, int level) {
        for (u32 i = 0; i < WORDS; i++) t[i] = word(&table[i * 4]);
        code[0] = game, code[1] = game / 2, code[2] = game * 2;
        apply(), apply();
        code[1] *= 2, code[2] /= 2;
        if (level == 3) apply();
    }
};

}  // namespace

bool open_secure_area(Rom &rom, std::string *err) {
    std::vector<u8> a(0x4000);
    u8 h[0x200];
    rom.read(0, h, sizeof h);
    if (word(h + 0x20) != AT || rom.size() < AT + a.size()) return true;  // (homebrew)
    rom.read(AT, a.data(), a.size());
    // (its check in the header is of the encrypted bytes: a file with them taken off doesn't match it)
    if (word(&a[0]) == 0xe7ffdeff || crc16(a.data(), a.size()) != (u32)(h[0x6c] | h[0x6d] << 8)) return true;
    const std::vector<u8> table = direct::ds_card_table(keys_folder);
    if (table.empty()) {
        *err = std::string("The start of this game's program is still encrypted, as ") + (h[0x12] == 3 ? "the DSi's shop gave it" : "its card has it") + ".\n\n"
               "  It opens with a file from your own 3DS, boot11.bin (or itcm.mem):\n  they are in GodMode9's drive M. A DS's or a DSi's bios7.bin will do too.\n"
               "  Put it in the folder 3ds-nx/keys.";
        return false;
    }
    u32 v[SIZE / 4];
    for (u32 i = 0; i < SIZE / 4; i++) v[i] = word(&a[i * 4]);
    Cipher(table, word(h + 0x0c), 2).dec(v);
    const Cipher c(table, word(h + 0x0c), 3);
    for (u32 i = 0; i < SIZE / 4; i += 2) c.dec(v + i);
    for (u32 i = 0; i < SIZE / 4; i++) put(&a[i * 4], v[i]);
    if (memcmp(a.data(), "encryObj", 8)) {
        *err = "The start of this game's program is damaged: it doesn't open with its own code.";
        return false;
    }
    put(&a[0], 0xe7ffdeff), put(&a[4], 0xe7ffdeff);  // (as the console leaves it)
    rom.patch(AT, a.data(), SIZE);
    log("[card] the start of the program was encrypted, and is open now\n");
    return true;
}

}  // namespace ds
#endif
