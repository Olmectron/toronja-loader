// The hash texture packs for Citra, Azahar and Toronja name their pictures by: CityHash64 of one level of a texture (texpack.cpp).
//   new scheme: the level's bytes in guest memory as they are (tiled, in the texture's own format);
//   old scheme: the level as Citra's texture decoder lays it out without converting it: linear, the bottom row first, in the format's
//     own bytes for RGBA8, RGB8, RGB5A1, RGB565 and RGBA4 (4, 3, 2, 2, 2 a pixel), as RGBA8 (r, g, b, a bytes) for the others; ETC1
//     differential colours that overflow wrap through a byte there, as they do here.
// Standard C++ only, so a test on the PC hashes with this same code.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "ext/cityhash64.h"

namespace texhash {

inline uint32_t level_bytes(uint32_t w, uint32_t h, uint32_t fmt) {
    static const uint8_t bits[14] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    return fmt < 14 ? w * h * bits[fmt] / 8 : 0;
}

inline uint32_t morton(uint32_t x, uint32_t y) {
    static const uint8_t xl[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const uint8_t yl[8] = {0x00, 0x02, 0x08, 0x0a, 0x20, 0x22, 0x28, 0x2a};
    return xl[x & 7] + yl[y & 7];
}

inline uint64_t load_le64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

// one ETC1 texel's RGB (x, y within the 4x4 block, y = 0 its first row in memory)
inline void etc1_texel(uint64_t blk, uint32_t x, uint32_t y, uint8_t out[3]) {
    static const int mod[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
    const uint32_t texel = 4 * x + y;
    if ((blk >> 32) & 1) std::swap(x, y);
    int c[3];
    if ((blk >> 33) & 1) {  // differential: a 5-bit base and, right of the split, a signed 3-bit delta
        for (int i = 0; i < 3; i++) {
            int v = (int)((blk >> (59 - 8 * i)) & 31);
            if (x >= 2) {
                int d = (int)((blk >> (56 - 8 * i)) & 7);
                v += d >= 4 ? d - 8 : d;
            }
            const uint8_t b = (uint8_t)v;
            c[i] = (uint8_t)((b << 3) | (b >> 2));
        }
    } else {
        for (int i = 0; i < 3; i++) {
            const uint32_t v = (uint32_t)(blk >> ((x < 2 ? 60 : 56) - 8 * i)) & 15;
            c[i] = (int)((v << 4) | v);
        }
    }
    const uint32_t table = x < 2 ? (blk >> 37) & 7 : (blk >> 34) & 7;
    int m = mod[table][(blk >> texel) & 1];
    if ((blk >> (16 + texel)) & 1) m = -m;
    for (int i = 0; i < 3; i++) out[i] = (uint8_t)std::clamp(c[i] + m, 0, 255);
}

// the level as Citra's decoder lays it out (the old scheme's bytes)
inline void untile(const uint8_t *src, uint32_t w, uint32_t h, uint32_t fmt, std::vector<uint8_t> &out) {
    static const uint8_t in_bits[14] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    const uint32_t ob = fmt == 0 ? 4 : fmt == 1 ? 3 : fmt <= 4 ? 2 : 4;
    const uint32_t tile_bytes = 64 * in_bits[fmt] / 8;
    out.resize((size_t)w * h * ob);
    const uint32_t tw = w / 8, th = h / 8;
    for (uint32_t ty = 0; ty < th; ty++)
        for (uint32_t tx = 0; tx < tw; tx++) {
            const uint8_t *tile = src + (size_t)(ty * tw + tx) * tile_bytes;
            for (uint32_t y = 0; y < 8; y++)
                for (uint32_t x = 0; x < 8; x++) {
                    uint8_t *d = out.data() + ((size_t)(h - 1 - (ty * 8 + y)) * w + tx * 8 + x) * ob;
                    const uint32_t m = morton(x, y);
                    switch (fmt) {
                    case 0: case 1: case 2: case 3: case 4: memcpy(d, tile + m * ob, ob); break;
                    case 5: { const uint8_t *p = tile + m * 2; d[0] = d[1] = d[2] = p[1], d[3] = p[0]; break; }  // IA8
                    case 6: { const uint8_t *p = tile + m * 2; d[0] = p[1], d[1] = p[0], d[2] = 0, d[3] = 255; break; }  // RG8
                    case 7: d[0] = d[1] = d[2] = tile[m], d[3] = 255; break;  // I8
                    case 8: d[0] = d[1] = d[2] = 0, d[3] = tile[m]; break;  // A8
                    case 9: {  // IA4
                        const uint8_t i = tile[m] >> 4, a = tile[m] & 15;
                        d[0] = d[1] = d[2] = (uint8_t)(i << 4 | i), d[3] = (uint8_t)(a << 4 | a);
                        break;
                    }
                    case 10: case 11: {  // I4, A4
                        const uint8_t b = tile[m >> 1], v = (m & 1) ? b >> 4 : b & 15, c = (uint8_t)(v << 4 | v);
                        if (fmt == 10) d[0] = d[1] = d[2] = c, d[3] = 255;
                        else d[0] = d[1] = d[2] = 0, d[3] = c;
                        break;
                    }
                    default: {  // 12 ETC1, 13 ETC1A4: four 4x4 blocks a tile, 8 bytes each (16, its alpha first)
                        const bool alpha = fmt == 13;
                        const uint8_t *sp = tile + ((x / 4) + 2 * (y / 4)) * (alpha ? 16 : 8);
                        const uint32_t bx = x & 3, by = y & 3;
                        uint8_t a = 255;
                        if (alpha) {
                            const uint32_t v = (uint32_t)(load_le64(sp) >> (4 * (bx * 4 + by))) & 15;
                            a = (uint8_t)(v << 4 | v);
                            sp += 8;
                        }
                        etc1_texel(load_le64(sp), bx, by, d);
                        d[3] = a;
                    }
                    }
                }
        }
}

// one level's hash; scratch: a buffer for the old scheme's layout
inline uint64_t level_hash(const uint8_t *src, uint32_t w, uint32_t h, uint32_t fmt, bool new_hash, std::vector<uint8_t> &scratch) {
    if (fmt > 13) return 0;
    if (new_hash) return cityhash::CityHash64(src, level_bytes(w, h, fmt));
    untile(src, w, h, fmt, scratch);
    return cityhash::CityHash64(scratch.data(), scratch.size());
}

}  // namespace texhash
