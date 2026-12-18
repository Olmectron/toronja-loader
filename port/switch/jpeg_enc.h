// A baseline JPEG encoder (YCbCr 4:2:0, the standard Huffman tables), for the shared screens (share_switch.cpp): no library to install.
// rgba: width x height pixels, R G B A bytes, rows top to bottom (bottom_up: bottom to top). quality 1..100 as libjpeg scales it.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace jpeg_enc {
namespace detail {
static const uint8_t k_zigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                     41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                     30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
static const uint8_t k_qy[64] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,  14, 13, 16, 24, 40,  57,
                                 69, 56, 14, 17, 22,  29,  51,  87,  80, 62, 18, 22, 37,  56,  68,  109, 103, 77, 24, 35, 55,  64,
                                 81, 104, 113, 92, 49, 64, 78,  87,  103, 121, 120, 101, 72, 92, 95,  98,  112, 100, 103, 99};
static const uint8_t k_qc[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99,
                                 99, 99, 47, 66, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
// the standard tables (ITU T.81 annex K): code counts per length, then the symbols
static const uint8_t k_dc_y_n[16] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t k_dc_c_n[16] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t k_dc_v[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t k_ac_y_n[16] = {0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
static const uint8_t k_ac_y_v[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1,
    0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56,
    0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85,
    0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa,
    0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6,
    0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9,
    0xfa};
static const uint8_t k_ac_c_n[16] = {0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
static const uint8_t k_ac_c_v[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42,
    0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19,
    0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55,
    0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83,
    0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8,
    0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4,
    0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9,
    0xfa};

struct Huff {
    uint16_t code[256];
    uint8_t len[256];
    Huff(const uint8_t *counts, const uint8_t *vals) {
        memset(len, 0, sizeof len);
        memset(code, 0, sizeof code);
        uint32_t c = 0, k = 0;
        for (int l = 1; l <= 16; l++) {
            for (int i = 0; i < counts[l - 1]; i++) code[vals[k]] = (uint16_t)c++, len[vals[k++]] = (uint8_t)l;
            c <<= 1;
        }
    }
};

struct Bits {
    std::vector<uint8_t> &out;
    uint32_t acc = 0;
    int n = 0;
    void put(uint32_t v, int len) {
        acc = acc << len | (v & ((1u << len) - 1));
        n += len;
        while (n >= 8) {
            const uint8_t b = (uint8_t)(acc >> (n - 8));
            out.push_back(b);
            if (b == 0xff) out.push_back(0);
            n -= 8;
        }
    }
    void flush() {
        if (n) put(0x7f, 8 - n);
    }
};

// forward DCT of an 8x8 block (the AAN algorithm, floats); the scale factors are in the quantization (make_div)
static inline void fdct(float *d) {
    for (int pass = 0; pass < 2; pass++) {
        const int s = pass ? 8 : 1, t = pass ? 1 : 8;
        for (int i = 0; i < 8; i++) {
            float *p = d + i * t;
            const float t0 = p[0] + p[7 * s], t7 = p[0] - p[7 * s], t1 = p[s] + p[6 * s], t6 = p[s] - p[6 * s];
            const float t2 = p[2 * s] + p[5 * s], t5 = p[2 * s] - p[5 * s], t3 = p[3 * s] + p[4 * s], t4 = p[3 * s] - p[4 * s];
            float t10 = t0 + t3, t13 = t0 - t3, t11 = t1 + t2, t12 = t1 - t2;
            p[0] = t10 + t11;
            p[4 * s] = t10 - t11;
            const float z1 = (t12 + t13) * 0.707106781f;
            p[2 * s] = t13 + z1;
            p[6 * s] = t13 - z1;
            t10 = t4 + t5;
            t11 = t5 + t6;
            t12 = t6 + t7;
            const float z5 = (t10 - t12) * 0.382683433f, z2 = 0.541196100f * t10 + z5, z4 = 1.306562965f * t12 + z5, z3 = t11 * 0.707106781f;
            const float z11 = t7 + z3, z13 = t7 - z3;
            p[5 * s] = z13 + z2;
            p[3 * s] = z13 - z2;
            p[s] = z11 + z4;
            p[7 * s] = z11 - z4;
        }
    }
}

static inline void block(Bits &b, float *d, const float *div, int &dc, const Huff &hdc, const Huff &hac) {
    fdct(d);
    int q[64];
    for (int i = 0; i < 64; i++) {
        const float v = d[i] * div[i];
        q[i] = (int)(v < 0 ? v - 0.5f : v + 0.5f);
    }
    auto bits_of = [](int v, int &nb) {
        int a = v < 0 ? -v : v;
        nb = 0;
        while (a) nb++, a >>= 1;
        return v < 0 ? v - 1 : v;
    };
    int nb;
    const int diff = q[0] - dc;
    dc = q[0];
    const int dv = bits_of(diff, nb);
    b.put(hdc.code[nb], hdc.len[nb]);
    if (nb) b.put((uint32_t)dv, nb);
    int run = 0;
    for (int i = 1; i < 64; i++) {
        const int v = q[k_zigzag[i]];
        if (!v) {
            run++;
            continue;
        }
        while (run > 15) b.put(hac.code[0xf0], hac.len[0xf0]), run -= 16;
        const int av = bits_of(v, nb);
        b.put(hac.code[run << 4 | nb], hac.len[run << 4 | nb]);
        b.put((uint32_t)av, nb);
        run = 0;
    }
    if (run) b.put(hac.code[0], hac.len[0]);
}
}  // namespace detail

inline void encode(const uint8_t *rgba, int width, int height, bool bottom_up, int quality, std::vector<uint8_t> &out) {
    using namespace detail;
    static const Huff hdc_y(k_dc_y_n, k_dc_v), hdc_c(k_dc_c_n, k_dc_v), hac_y(k_ac_y_n, k_ac_y_v), hac_c(k_ac_c_n, k_ac_c_v);
    out.clear();
    out.reserve((size_t)width * height / 4);
    quality = quality < 1 ? 1 : quality > 100 ? 100 : quality;
    const int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    uint8_t qt[2][64];
    float div[2][64];
    static const float aan[8] = {1.0f, 1.387039845f, 1.306562965f, 1.175875602f, 1.0f, 0.785694958f, 0.541196100f, 0.275899379f};
    for (int t = 0; t < 2; t++)
        for (int i = 0; i < 64; i++) {
            int v = ((t ? k_qc : k_qy)[i] * scale + 50) / 100;
            v = v < 1 ? 1 : v > 255 ? 255 : v;
            qt[t][i] = (uint8_t)v;
            div[t][i] = 1.0f / (v * aan[i >> 3] * aan[i & 7] * 8.0f);
        }
    auto p8 = [&](int v) { out.push_back((uint8_t)v); };
    auto p16 = [&](int v) { p8(v >> 8), p8(v); };
    p16(0xffd8);
    p16(0xffe0), p16(16);
    for (char c : {'J', 'F', 'I', 'F', '\0'}) p8(c);
    p16(0x0101), p8(0), p16(1), p16(1), p8(0), p8(0);
    for (int t = 0; t < 2; t++) {
        p16(0xffdb), p16(67), p8(t);
        for (int i = 0; i < 64; i++) p8(qt[t][k_zigzag[i]]);
    }
    p16(0xffc0), p16(17), p8(8), p16(height), p16(width), p8(3);
    p8(1), p8(0x22), p8(0);
    p8(2), p8(0x11), p8(1);
    p8(3), p8(0x11), p8(1);
    auto dht = [&](int id, const uint8_t *n, const uint8_t *v) {
        int total = 0;
        for (int i = 0; i < 16; i++) total += n[i];
        p16(0xffc4), p16(19 + total), p8(id);
        for (int i = 0; i < 16; i++) p8(n[i]);
        for (int i = 0; i < total; i++) p8(v[i]);
    };
    dht(0x00, k_dc_y_n, k_dc_v), dht(0x10, k_ac_y_n, k_ac_y_v), dht(0x01, k_dc_c_n, k_dc_v), dht(0x11, k_ac_c_n, k_ac_c_v);
    p16(0xffda), p16(12), p8(3), p8(1), p8(0x00), p8(2), p8(0x11), p8(3), p8(0x11), p8(0), p8(63), p8(0);

    Bits b{out};
    int dcy = 0, dcb = 0, dcr = 0;
    float y[4][64], cb[64], cr[64];
    for (int my = 0; my < height; my += 16)
        for (int mx = 0; mx < width; mx += 16) {
            float sb[64] = {}, sr[64] = {};
            for (int py = 0; py < 16; py++) {
                int row = my + py < height ? my + py : height - 1;
                if (bottom_up) row = height - 1 - row;
                const uint8_t *line = rgba + (size_t)row * width * 4;
                for (int px = 0; px < 16; px++) {
                    const uint8_t *p = line + (size_t)(mx + px < width ? mx + px : width - 1) * 4;
                    const float r = p[0], g = p[1], bl = p[2];
                    y[(py >> 3) * 2 + (px >> 3)][(py & 7) * 8 + (px & 7)] = 0.299f * r + 0.587f * g + 0.114f * bl - 128.0f;
                    const int ci = (py >> 1) * 8 + (px >> 1);
                    sb[ci] += -0.168736f * r - 0.331264f * g + 0.5f * bl;
                    sr[ci] += 0.5f * r - 0.418688f * g - 0.081312f * bl;
                }
            }
            for (int i = 0; i < 64; i++) cb[i] = sb[i] * 0.25f, cr[i] = sr[i] * 0.25f;
            for (int k = 0; k < 4; k++) block(b, y[k], div[0], dcy, hdc_y, hac_y);
            block(b, cb, div[1], dcb, hdc_c, hac_c);
            block(b, cr, div[1], dcr, hdc_c, hac_c);
        }
    b.flush();
    p16(0xffd9);
}
}  // namespace jpeg_enc
