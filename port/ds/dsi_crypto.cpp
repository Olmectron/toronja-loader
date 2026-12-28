// What a DSi does with keys: AES as its engine has it, SHA-1 and RSA as its BIOS does them.
#include "dsi.h"

namespace ds {

static u32 rol(u32 v, int n) { return v << n | v >> (32 - n); }

void Sha1::block(const u8 *p) {
    u32 w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 16; i++) w[i] = (u32)p[i * 4] << 24 | p[i * 4 + 1] << 16 | p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; i++) {
        const u32 f = i < 20 ? (b & c) | (~b & d) : i < 40 ? b ^ c ^ d : i < 60 ? (b & c) | (b & d) | (c & d) : b ^ c ^ d;
        static const u32 k[4] = {0x5a827999, 0x6ed9eba1, 0x8f1bbcdc, 0xca62c1d6};
        const u32 t = rol(a, 5) + f + e + k[i / 20] + w[i];
        e = d, d = c, c = rol(b, 30), b = a, a = t;
    }
    h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
}

void Sha1::whole(const u8 *p, size_t n, u8 to[20]) {
    Sha1 s;
    size_t at = 0;
    for (; at + 64 <= n; at += 64) s.block(p + at);
    u8 last[128] = {};
    const size_t left = n - at, end = left < 56 ? 64 : 128;
    if (left) memcpy(last, p + at, left);
    last[left] = 0x80;
    for (int i = 0; i < 8; i++) last[end - 1 - i] = (u8)((u64)n * 8 >> (8 * i));
    for (size_t o = 0; o < end; o += 64) s.block(last + o);
    for (int i = 0; i < 20; i++) to[i] = (u8)(s.h[i / 4] >> (24 - 8 * (i % 4)));
}

// ---------------------------------------------------------------- AES-128
namespace {
struct Box {
    u8 s[256];
    static u8 x2(u8 v) { return (u8)(v << 1 ^ (v >> 7) * 0x1b); }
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
    }
};
const Box k_box;
}  // namespace

void aes_expand(const u8 key[16], u8 r[176]) {
    memcpy(r, key, 16);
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

void aes_block(const u8 r[176], u8 b[16]) {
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

void aes_ctr_dsi(const u8 key[16], const u8 iv[16], u8 *p, size_t n) {
    u8 k[16], r[176], c[16];
    for (int i = 0; i < 16; i++) k[i] = key[15 - i], c[i] = iv[15 - i];
    aes_expand(k, r);
    for (size_t at = 0; at < n; at += 16) {
        u8 b[16];
        memcpy(b, c, 16);
        aes_block(r, b);
        for (size_t i = 0; i < 16 && at + i < n; i++) p[at + i] ^= b[15 - i];
        for (int i = 15; i >= 0 && !++c[i]; i--) {}
    }
}

void dsi_scramble(const u8 x[16], const u8 y[16], u8 key[16]) {  // ((x ^ y) + a constant) turned left 42 bits
    static const u8 k_add[16] = {0x79, 0x3e, 0x4f, 0x1a, 0x5f, 0x0f, 0x68, 0x2a, 0x58, 0x02, 0x59, 0x29, 0x4e, 0xfb, 0xfe, 0xff};
    u8 v[16];
    u32 carry = 0;
    for (int i = 0; i < 16; i++) carry += (x[i] ^ y[i]) + k_add[i], v[i] = (u8)carry, carry >>= 8;
    for (int i = 0; i < 16; i++) key[i] = (u8)(v[(i + 16 - 5) & 15] << 2 | v[(i + 16 - 6) & 15] >> 6);
}

// ---------------------------------------------------------------- RSA
namespace {
struct Big {
    u32 w[33] = {};  // (a word more than it needs: a sum before it is brought back)
};
bool less(const Big &a, const Big &b) {
    for (int i = 32; i >= 0; i--)
        if (a.w[i] != b.w[i]) return a.w[i] < b.w[i];
    return false;
}
void take(Big &a, const Big &b) {
    u64 borrow = 0;
    for (int i = 0; i < 33; i++) {
        const u64 v = (u64)a.w[i] - b.w[i] - borrow;
        a.w[i] = (u32)v, borrow = v >> 63;
    }
}
Big times(const Big &a, const Big &b, const Big &m) {  // a * b mod m, a bit of b at a time
    Big r;
    for (int bit = 1023; bit >= 0; bit--) {
        for (int i = 32; i > 0; i--) r.w[i] = r.w[i] << 1 | r.w[i - 1] >> 31;
        r.w[0] <<= 1;
        if (!less(r, m)) take(r, m);
        if (!(b.w[bit / 32] >> (bit % 32) & 1)) continue;
        u64 carry = 0;
        for (int i = 0; i < 33; i++) carry += (u64)r.w[i] + a.w[i], r.w[i] = (u32)carry, carry >>= 32;
        if (!less(r, m)) take(r, m);
    }
    return r;
}
Big big(const u8 *p) {
    Big b;
    for (int i = 0; i < 128; i++) b.w[i / 4] |= (u32)p[127 - i] << (8 * (i % 4));
    return b;
}
}  // namespace

bool rsa_1024(const u8 key[128], const u8 in[128], u8 out[128]) {
    const Big m = big(key), a = big(in);
    if (!(m.w[31] >> 24) || !less(a, m)) return false;
    Big r = a;
    for (int i = 0; i < 16; i++) r = times(r, r, m);
    r = times(r, a, m);
    for (int i = 0; i < 128; i++) out[127 - i] = (u8)(r.w[i / 4] >> (8 * (i % 4)));
    return true;
}

}  // namespace ds
