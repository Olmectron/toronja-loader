#if defined(RECOMP_UNIVERSAL) || defined(DIRECT_PC)
#include "crypto.h"

#include <algorithm>

#if (defined(__x86_64__) || defined(__i386__)) && !defined(__SWITCH__)
#define PC_CRYPTO 1
#include <immintrin.h>
#endif

namespace direct {

Hash sha256(const void *p, size_t n) {
    Sha256 s;
    s.add(p, n);
    return s.end();
}

bool crypto_works() {  // NIST SP 800-38A, AES-128: F.2.2 and F.5.2. FIPS 180-4: "abc"
    const Key k = {{0x2b, 0x7e, 0x15, 0x16, 0x28, 0xae, 0xd2, 0xa6, 0xab, 0xf7, 0x15, 0x88, 0x09, 0xcf, 0x4f, 0x3c}};
    const u8 plain[32] = {0x6b, 0xc1, 0xbe, 0xe2, 0x2e, 0x40, 0x9f, 0x96, 0xe9, 0x3d, 0x7e, 0x11, 0x73, 0x93, 0x17, 0x2a,
                          0xae, 0x2d, 0x8a, 0x57, 0x1e, 0x03, 0xac, 0x9c, 0x9e, 0xb7, 0x6f, 0xac, 0x45, 0xaf, 0x8e, 0x51};
    u8 cbc[32] = {0x76, 0x49, 0xab, 0xac, 0x81, 0x19, 0xb2, 0x46, 0xce, 0xe9, 0x8e, 0x9b, 0x12, 0xe9, 0x19, 0x7d,
                  0x50, 0x86, 0xcb, 0x9b, 0x50, 0x72, 0x19, 0xee, 0x95, 0xdb, 0x11, 0x3a, 0x91, 0x76, 0x78, 0xb2};
    u8 ctr[32] = {0x87, 0x4d, 0x61, 0x91, 0xb6, 0x20, 0xe3, 0x26, 0x1b, 0xef, 0x68, 0x64, 0x99, 0x0d, 0xb6, 0xce,
                  0x98, 0x06, 0xf6, 0x6b, 0x79, 0x70, 0xfd, 0xff, 0x86, 0x17, 0x18, 0x7b, 0xb9, 0xff, 0xfd, 0xff};
    const u8 abc[4] = {0xba, 0x78, 0x16, 0xbf};
    Key up, f0;
    for (int i = 0; i < 16; i++) up.b[i] = (u8)i, f0.b[i] = (u8)(0xf0 + i);
    aes_cbc_decrypt(k, up, cbc, 32);
    aes_ctr(k, f0, 0, ctr, 5), aes_ctr(k, f0, 5, ctr + 5, 27);  // (in two pieces, the second from inside a block)
    return !memcmp(cbc, plain, 32) && !memcmp(ctr, plain, 32) && !memcmp(sha256("abc", 3).b, abc, 4);
}

static Key counter(const Key &iv, u64 blocks) {
    Key c = iv;
    for (int i = 15; i >= 0 && blocks; i--) blocks += c.b[i], c.b[i] = (u8)blocks, blocks >>= 8;
    return c;
}

#if defined(__SWITCH__) && !defined(TORONJA_DESKTOP)
Sha256::Sha256() { sha256ContextCreate(&c); }
void Sha256::add(const void *p, size_t n) { sha256ContextUpdate(&c, p, n); }
Hash Sha256::end() {
    Hash h;
    sha256ContextGetHash(&c, h.b);
    return h;
}

void aes_encrypt(const Key &k, u8 *p, size_t n) {
    Aes128Context c;
    aes128ContextCreate(&c, k.b, true);
    for (size_t o = 0; o + 16 <= n; o += 16) aes128EncryptBlock(&c, p + o, p + o);
}

void aes_ctr(const Key &k, const Key &iv, u64 at, u8 *p, size_t n) {
    Aes128CtrContext c;
    const Key ctr = counter(iv, at / 16);
    aes128CtrContextCreate(&c, k.b, ctr.b);
    if (const size_t in = at % 16) {  // (begun inside a block)
        u8 b[16] = {};
        const size_t m = std::min(n, 16 - in);
        memcpy(b + in, p, m);
        aes128CtrCrypt(&c, b, b, 16);
        memcpy(p, b + in, m);
        p += m, n -= m;
    }
    if (n) aes128CtrCrypt(&c, p, p, n);
}

void aes_cbc_decrypt(const Key &k, const Key &iv, u8 *p, size_t n) {
    Aes128CbcContext c;
    aes128CbcContextCreate(&c, k.b, iv.b, false);
    aes128CbcDecrypt(&c, p, p, n & ~(size_t)15);
}

#else
static u32 ror(u32 v, int n) { return v >> n | v << (32 - n); }

// (the constants: the fractions of the first primes' square and cube roots)
static const u32 k_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74,
    0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d,
    0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e,
    0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
    0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

Sha256::Sha256() {
    static const u32 k[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(h, k, sizeof h);
}

#ifdef PC_CRYPTO
// The processor's own instructions, where it has them: a game of 2.6 GB took two minutes and a half to decrypt without
static const bool k_has_aes = __builtin_cpu_supports("aes") && __builtin_cpu_supports("sse4.1");
static const bool k_has_sha = [] {
    unsigned a = 0, b = 0, c = 0, d = 0;
    __asm__("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(7), "c"(0));
    return b >> 29 & 1 && __builtin_cpu_supports("sse4.1");
}();

__attribute__((target("sha,sse4.1"))) static void sha_block(u32 *h, const u8 *p) {
    const __m128i turn = _mm_set_epi64x(0x0c0d0e0f08090a0bll, 0x0405060700010203ll);
    // (the instructions want a b e f and c d g h together)
    const __m128i dcba = _mm_loadu_si128((const __m128i *)h), hgfe = _mm_loadu_si128((const __m128i *)(h + 4));
    const __m128i cdab = _mm_shuffle_epi32(dcba, 0xB1), efgh = _mm_shuffle_epi32(hgfe, 0x1B);
    __m128i x = _mm_alignr_epi8(cdab, efgh, 8), y = _mm_blend_epi16(efgh, cdab, 0xF0);
    const __m128i x0 = x, y0 = y;
    __m128i w[4];
    for (int i = 0; i < 16; i++) {
        if (i < 4) w[i] = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i *)(p + 16 * i)), turn);
        else {
            const __m128i a = w[i & 3], b = w[(i + 1) & 3], c = w[(i + 2) & 3], d = w[(i + 3) & 3];
            w[i & 3] = _mm_sha256msg2_epu32(_mm_add_epi32(_mm_sha256msg1_epu32(a, b), _mm_alignr_epi8(d, c, 4)), d);
        }
        const __m128i k = _mm_add_epi32(w[i & 3], _mm_loadu_si128((const __m128i *)(k_k + 4 * i)));
        y = _mm_sha256rnds2_epu32(y, x, k);
        x = _mm_sha256rnds2_epu32(x, y, _mm_shuffle_epi32(k, 0x0E));
    }
    x = _mm_add_epi32(x, x0), y = _mm_add_epi32(y, y0);
    const __m128i feba = _mm_shuffle_epi32(x, 0x1B), dchg = _mm_shuffle_epi32(y, 0xB1);
    _mm_storeu_si128((__m128i *)h, _mm_blend_epi16(feba, dchg, 0xF0));
    _mm_storeu_si128((__m128i *)(h + 4), _mm_alignr_epi8(dchg, feba, 8));
}
#endif

void Sha256::block(const u8 *p) {
#ifdef PC_CRYPTO
    if (k_has_sha) return sha_block(h, p);
#endif
    u32 w[64], s[8];
    for (int i = 0; i < 16; i++) w[i] = (u32)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7] + (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
    memcpy(s, h, sizeof s);
    for (int i = 0; i < 64; i++) {
        const u32 a = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k_k[i] + w[i];
        const u32 b = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(s + 1, s, 28);
        s[4] += a, s[0] = a + b;
    }
    for (int i = 0; i < 8; i++) h[i] += s[i];
}

void Sha256::add(const void *d, size_t n) {
    const u8 *p = (const u8 *)d;
    for (size_t in = size % 64; n;) {
        if (!in && n >= 64) {
            block(p), p += 64, n -= 64, size += 64;
            continue;
        }
        const size_t m = std::min(n, 64 - in);
        memcpy(buf + in, p, m), p += m, n -= m, size += m, in += m;
        if (in == 64) block(buf), in = 0;
    }
}

Hash Sha256::end() {
    const u64 bits = size * 8;
    const u8 one = 0x80, zero = 0;
    add(&one, 1);
    while (size % 64 != 56) add(&zero, 1);
    u8 l[8];
    for (int i = 0; i < 8; i++) l[i] = (u8)(bits >> (56 - 8 * i));
    add(l, 8);
    Hash r;
    for (int i = 0; i < 32; i++) r.b[i] = (u8)(h[i / 4] >> (24 - 8 * (i % 4)));
    return r;
}

namespace {
struct Box {
    u8 s[256], i[256];
    static u8 x2(u8 v) { return (u8)(v << 1 ^ (v >> 7) * 0x1B); }
    static u8 mul(u8 a, u8 b) {
        u8 r = 0;
        for (; b; b >>= 1, a = x2(a))
            if (b & 1) r ^= a;
        return r;
    }
    Box() {
        u8 p = 1, q = 1;
        do {
            p = (u8)(p ^ x2(p));
            q ^= q << 1, q ^= q << 2, q ^= q << 4;
            if (q & 0x80) q ^= 9;
            auto rl = [&](int n) { return (u8)(q << n | q >> (8 - n)); };
            s[p] = (u8)(q ^ rl(1) ^ rl(2) ^ rl(3) ^ rl(4) ^ 0x63);
        } while (p != 1);
        s[0] = 0x63;
        for (int k = 0; k < 256; k++) i[s[k]] = (u8)k;
        for (int k = 0; k < 256; k++) m9[k] = mul((u8)k, 9), m11[k] = mul((u8)k, 11), m13[k] = mul((u8)k, 13), m14[k] = mul((u8)k, 14);
    }
    u8 m9[256], m11[256], m13[256], m14[256];
};
const Box k_box;

struct Aes {
    u8 r[176];
    explicit Aes(const Key &k) {
        memcpy(r, k.b, 16);
        u8 c = 1;
        for (int i = 16; i < 176; i += 4) {
            u8 t[4] = {r[i - 4], r[i - 3], r[i - 2], r[i - 1]};
            if (i % 16 == 0) {
                const u8 f = t[0];
                t[0] = k_box.s[t[1]] ^ c, t[1] = k_box.s[t[2]], t[2] = k_box.s[t[3]], t[3] = k_box.s[f], c = Box::x2(c);
            }
            for (int j = 0; j < 4; j++) r[i + j] = r[i - 16 + j] ^ t[j];
        }
    }
    void enc(u8 *b) const {
        for (int j = 0; j < 16; j++) b[j] ^= r[j];
        for (int n = 1; n <= 10; n++) {
            u8 t[16];
            for (int j = 0; j < 16; j++) t[j] = k_box.s[b[(j + 4 * (j % 4)) % 16]];
            if (n < 10)
                for (int c = 0; c < 16; c += 4) {
                    const u8 all = t[c] ^ t[c + 1] ^ t[c + 2] ^ t[c + 3], first = t[c];
                    for (int j = 0; j < 4; j++) t[c + j] ^= all ^ Box::x2(t[c + j] ^ (j < 3 ? t[c + j + 1] : first));
                }
            for (int j = 0; j < 16; j++) b[j] = t[j] ^ r[n * 16 + j];
        }
    }
    void dec(u8 *b) const {
        for (int n = 10; n >= 1; n--) {
            u8 t[16];
            for (int j = 0; j < 16; j++) b[j] ^= r[n * 16 + j];
            if (n < 10)
                for (int c = 0; c < 16; c += 4) {
                    const u8 v[4] = {b[c], b[c + 1], b[c + 2], b[c + 3]};
                    for (int j = 0; j < 4; j++)
                        b[c + j] = k_box.m14[v[j]] ^ k_box.m11[v[(j + 1) % 4]] ^ k_box.m13[v[(j + 2) % 4]] ^ k_box.m9[v[(j + 3) % 4]];
                }
            for (int j = 0; j < 16; j++) t[(j + 4 * (j % 4)) % 16] = k_box.i[b[j]];
            memcpy(b, t, 16);
        }
        for (int j = 0; j < 16; j++) b[j] ^= r[j];
    }
};

#ifdef PC_CRYPTO
#define WITH_AES __attribute__((target("aes,sse4.1")))
struct Fast {  // the same with the processor's instructions, eight blocks at a time (they take their turns inside it)
    __m128i k[11];
    WITH_AES Fast(const Aes &a, bool back) {
        for (int i = 0; i < 11; i++) k[i] = _mm_loadu_si128((const __m128i *)(a.r + 16 * i));
        if (back) {
            std::reverse(k, k + 11);
            for (int i = 1; i < 10; i++) k[i] = _mm_aesimc_si128(k[i]);
        }
    }
    WITH_AES void ctr(Key c, u8 *p, size_t n) const {  // whole blocks
        u64 hi = 0, lo = 0;
        for (int i = 0; i < 8; i++) hi = hi << 8 | c.b[i], lo = lo << 8 | c.b[8 + i];
        while (n) {
            const size_t m = std::min<size_t>(n / 16, 8);
            __m128i v[8];
            for (size_t i = 0; i < m; i++, hi += !++lo) v[i] = _mm_xor_si128(_mm_set_epi64x((s64)__builtin_bswap64(lo), (s64)__builtin_bswap64(hi)), k[0]);
            for (int r = 1; r < 10; r++)
                for (size_t i = 0; i < m; i++) v[i] = _mm_aesenc_si128(v[i], k[r]);
            for (size_t i = 0; i < m; i++, p += 16, n -= 16)
                _mm_storeu_si128((__m128i *)p, _mm_xor_si128(_mm_aesenclast_si128(v[i], k[10]), _mm_loadu_si128((const __m128i *)p)));
        }
    }
    WITH_AES void cbc(const Key &iv, u8 *p, size_t n) const {
        __m128i was = _mm_loadu_si128((const __m128i *)iv.b);
        while (n >= 16) {
            const size_t m = std::min<size_t>(n / 16, 8);
            __m128i in[8], v[8];
            for (size_t i = 0; i < m; i++) in[i] = _mm_loadu_si128((const __m128i *)(p + 16 * i)), v[i] = _mm_xor_si128(in[i], k[0]);
            for (int r = 1; r < 10; r++)
                for (size_t i = 0; i < m; i++) v[i] = _mm_aesdec_si128(v[i], k[r]);
            for (size_t i = 0; i < m; i++, p += 16, n -= 16) _mm_storeu_si128((__m128i *)p, _mm_xor_si128(_mm_aesdeclast_si128(v[i], k[10]), was)), was = in[i];
        }
    }
};
#endif
}  // namespace

void aes_encrypt(const Key &k, u8 *p, size_t n) {
    const Aes a(k);
    for (size_t o = 0; o + 16 <= n; o += 16) a.enc(p + o);
}

void aes_ctr(const Key &k, const Key &iv, u64 at, u8 *p, size_t n) {
    const Aes a(k);
    for (size_t done = 0; done < n;) {
        Key c = counter(iv, (at + done) / 16);
#ifdef PC_CRYPTO
        if (const size_t whole = (n - done) & ~(size_t)15; k_has_aes && whole && (at + done) % 16 == 0) {
            Fast(a, false).ctr(c, p + done, whole), done += whole;
            continue;
        }
#endif
        a.enc(c.b);
        for (size_t in = (at + done) % 16; in < 16 && done < n; in++) p[done++] ^= c.b[in];
    }
}

void aes_cbc_decrypt(const Key &k, const Key &iv, u8 *p, size_t n) {
    const Aes a(k);
#ifdef PC_CRYPTO
    if (k_has_aes) return Fast(a, true).cbc(iv, p, n);
#endif
    Key was = iv;
    for (size_t o = 0; o + 16 <= n; o += 16) {
        Key now;
        memcpy(now.b, p + o, 16);
        a.dec(p + o);
        for (int j = 0; j < 16; j++) p[o + j] ^= was.b[j];
        was = now;
    }
}

void aes_cbc_encrypt(const Key &k, const Key &iv, u8 *p, size_t n) {
    const Aes a(k);
    const u8 *was = iv.b;
    for (size_t o = 0; o + 16 <= n; was = p + o, o += 16) {
        for (int j = 0; j < 16; j++) p[o + j] ^= was[j];
        a.enc(p + o);
    }
}
#endif

}  // namespace direct
#endif
