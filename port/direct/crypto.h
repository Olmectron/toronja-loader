// AES-128 and SHA-256 for 3DS files: the console's own instructions through libnx, plain C++ on the PC (the tests)
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
#include <switch.h>
#endif

namespace direct {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s64 = int64_t;

struct Key {
    u8 b[16] = {};
    bool operator==(const Key &o) const { return !memcmp(b, o.b, 16); }
};
struct Hash {
    u8 b[32] = {};
    bool operator==(const Hash &o) const { return !memcmp(b, o.b, 32); }
};

class Sha256 {
public:
    Sha256();
    void add(const void *p, size_t n);
    Hash end();

private:
#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
    Sha256Context c;
#else
    void block(const u8 *p);
    u32 h[8];
    u8 buf[64];
    u64 size = 0;
#endif
};
Hash sha256(const void *p, size_t n);

// CTR at a place: the counter is iv (big endian) + at / 16; `at` can be anywhere, also inside a block
void aes_ctr(const Key &k, const Key &iv, u64 at, u8 *p, size_t n);
// CBC, whole blocks. iv is the block before
void aes_cbc_decrypt(const Key &k, const Key &iv, u8 *p, size_t n);

void aes_encrypt(const Key &k, u8 *p, size_t n);  // whole blocks, each alone
bool crypto_works();  // the standard's own examples come out right

#if !defined(__SWITCH__) || defined(TORONJA_DESKTOP)
void aes_cbc_encrypt(const Key &k, const Key &iv, u8 *p, size_t n);  // (the tests')
#endif

}  // namespace direct
