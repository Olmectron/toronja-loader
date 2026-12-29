// A 3D picture's polygons (Frame3D) as a GPU draws them again, larger: its textures told apart and decoded, its corners as triangles, in
// the order the DS's rendering engine drew them. For present_dk.cpp (the consoles) and desktop/present_gl.cpp (PCs).
#pragma once
#include "ds.h"

#include <algorithm>
#include <vector>

namespace ds::draw3d {

// the bytes [at, at + len) of a memory that wraps at mask + 1, hashed
inline u64 hash_bytes(u64 h, const u8 *mem, u32 mask, u32 at, u32 len) {
    u32 i = 0;
    for (; i + 8 <= len; i += 8) {
        const u32 a = (at + i) & mask;
        u64 v;
        if (a + 8 <= mask + 1) {
            memcpy(&v, mem + a, 8);
        } else {
            v = 0;
            for (int k = 0; k < 8; k++) v |= (u64)mem[(a + k) & mask] << (8 * k);
        }
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < len; i++) h = (h ^ mem[(at + i) & mask]) * 0x100000001b3ull;
    return h;
}

// what a texture's look depends on (as gpu3d.cpp's texel reads it): its texels' bytes and the palette colours they can use
inline u64 content_hash(const Frame3D &f, u32 tex, u32 pltt, u32 w, u32 h) {
    const int fmt = (tex >> 26) & 7;
    const u32 base = (tex & 0xffff) << 3, pbase = pltt << 4;
    static const u8 k_bits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
    u64 sum = hash_bytes(0xcbf29ce484222325ull, f.tex, 0x7ffff, base, w * h * k_bits[fmt] / 8);
    switch (fmt) {
    case 1: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 32 * 2);
    case 2: return hash_bytes(sum, f.pal, 0x1ffff, pltt << 3, 4 * 2);
    case 3: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 16 * 2);
    case 4: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 256 * 2);
    case 6: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 8 * 2);
    case 5: {  // (each 4x4 block's palette word, and the colours the words reach)
        u32 ia = ((base & 0x1ffff) >> 1) + 0x20000;
        if ((base >> 17) == 2) ia += 0x10000;
        const u32 blocks = (w / 4) * (h / 4);
        sum = hash_bytes(sum, f.tex, 0x7ffff, ia, blocks * 2);
        u32 top = 0;
        for (u32 b = 0; b < blocks; b++) {
            const u8 *q = f.tex + ((ia + b * 2) & 0x7ffff);
            top = std::max<u32>(top, (u32)((q[0] | q[1] << 8) & 0x3fff));
        }
        return hash_bytes(sum, f.pal, 0x1ffff, pbase, top * 4 + 8);
    }
    default: return sum;
    }
}

inline u32 to_rgba8(u32 tx) {
    const u32 r = tx & 31, gg = (tx >> 5) & 31, b = (tx >> 10) & 31, a = (tx >> 16) & 31;
    return (a * 255 / 31) << 24 | (b << 3 | b >> 2) << 16 | (gg << 3 | gg >> 2) << 8 | (r << 3 | r >> 2);
}
inline void decode(const Frame3D &f, const Poly3D &p, u32 w, u32 h, u32 *out) {
    for (u32 t = 0; t < h; t++)
        for (u32 s = 0; s < w; s++) out[t * w + s] = to_rgba8(gpu3d_texel(f, p.tex, p.pltt, (int)s, (int)t));
}

// A polygon's texture, told apart from the others: none (false), or its size, and a number that stays the same while it looks the same
struct Texture {
    u32 params, w, h;
    u64 key;  // within this picture
};
inline bool texture_of(const Frame3D &f, const Poly3D &p, Texture *t) {
    const int fmt = (p.tex >> 26) & 7;
    if (!(f.disp3d & 1) || !fmt || !f.textured) return false;
    t->params = p.tex & 0x1ff0ffffu;  // (not the wrap bits: the sampler's)
    t->key = (u64)t->params << 32 | (fmt == 7 ? 0 : p.pltt);
    t->w = 8u << ((p.tex >> 20) & 7), t->h = 8u << ((p.tex >> 23) & 7);
    return true;
}
inline u64 look_now(const Frame3D &f, const Poly3D &p, const Texture &t) { return content_hash(f, t.params, p.pltt, t.w, t.h) ^ t.key * 0x9e3779b97f4a7c15ull; }
// (known already while the texture memory stays as it is: Frame3D::textures)
inline u64 look_of(const Frame3D &f, const Poly3D &p, const Texture &t) {
    static thread_local struct { u64 key, look; } known[256];
    const u64 key = ((f.textures ^ t.key * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull) | 1;
    auto &k = known[key >> 56];
    if (k.key != key) k.look = look_now(f, p, t), k.key = key;
    return k.look;
}

// a corner: its place (clip y +1 at the top, z 0 to 1), its colour and alpha (0-31), its texture coordinates, how it's drawn and
// whether it has a texture (shaders/poly_vsh.glsl)
struct Corner {
    float pos[4], color[4], uv_mode[4];
};
// corners drawn alike, one after another. wrap: 0 to 8, three kinds (held, repeated, mirrored) for t in each of three for s
struct Run {
    u32 first, count, tex, wrap;
    bool translucent, write_depth, equal;
};

// the corners, as triangles, in the order drawn (opaque ones first, then the translucent); texture: a polygon's, 0 for none
template <class F> u32 corners(const Frame3D &f, Corner *pv, u32 most, std::vector<Run> &runs, F texture) {
    u32 nv = 0;
    const float ax = (float)f.around.x, ay = (float)f.around.y;
    // a flat polygon from one side of the screen to the other, in a scene: what darkens it all, or a backdrop. It goes to the new sides too
    auto spread = [&](const Poly3D &p, bool on[2]) {
        on[0] = on[1] = false;
        if (!p.flat || !(f.deep || f.beside)) return;
        for (int a = 0; a < 2; a++) {
            float lo = 1e9f, hi = -1e9f;
            for (int i = 0; i < p.nv; i++) lo = std::min(lo, p.v[i][a]), hi = std::max(hi, p.v[i][a]);
            on[a] = lo < 0.6f && hi > (a ? 191.4f : 255.4f);
        }
    };
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < f.npolys; k++) {
            const Poly3D &p = f.polys[k];
            if (p.translucent != (pass == 1)) continue;
            const int alpha = (p.attr >> 16) & 31;
            if (!alpha) continue;  // (wire frames: not yet)
            if (nv + (p.nv - 2) * 3u > most) break;
            const u32 tex = texture(p);
            const u32 tw = 8u << ((p.tex >> 20) & 7), th = 8u << ((p.tex >> 23) & 7);
            auto kind = [](u32 rep, u32 flip) { return rep ? (flip ? 2u : 1u) : 0u; };
            const u32 wrap = kind((p.tex >> 16) & 1, (p.tex >> 18) & 1) * 3 + kind((p.tex >> 17) & 1, (p.tex >> 19) & 1);
            const Run r{nv, 0, tex, wrap, pass == 1, !p.translucent || ((p.attr >> 11) & 1), ((p.attr >> 14) & 1) != 0};
            if (runs.empty() || runs.back().tex != r.tex || runs.back().wrap != r.wrap || runs.back().translucent != r.translucent ||
                runs.back().write_depth != r.write_depth || runs.back().equal != r.equal)
                runs.push_back(r);
            const float mode = (float)((p.attr >> 4) & 3);
            bool wider[2];
            spread(p, wider);
            auto at = [](float v, float size, float more, bool on) { return on && v < 0.6f ? v - more : on && v > size - 0.6f ? v + more : v; };
            for (int t = 1; t + 1 < p.nv; t++) {
                const int idx[3] = {0, t, t + 1};
                for (int c : idx) {
                    const float *v = p.v[c];
                    Corner &o = pv[nv++];
                    const float w = v[3];
                    const float depth = f.wbuf ? (w > 0 ? w / (w + 1.0f) : 0.0f) : v[2] * 0.5f + 0.5f;
                    const float x = at(v[0], 256, ax, wider[0]), y = at(v[1], 192, ay, wider[1]);
                    o.pos[0] = ((x - 128) / (128 + ax)) * w, o.pos[1] = ((96 - y) / (96 + ay)) * w, o.pos[2] = depth * w, o.pos[3] = w;
                    o.color[0] = v[4], o.color[1] = v[5], o.color[2] = v[6], o.color[3] = (float)alpha;
                    o.uv_mode[0] = v[7] / (float)tw, o.uv_mode[1] = v[8] / (float)th, o.uv_mode[2] = mode, o.uv_mode[3] = tex ? 1.0f : 0.0f;
                }
            }
            runs.back().count = nv - runs.back().first;
        }
    return nv;
}

// the engine's block: the toon table, the alpha test's reference (-1: off), highlight
inline void engine_block(const Frame3D &f, float ub[132]) {
    for (int i = 0; i < 32; i++) {
        const u16 c = f.toon[i];
        ub[i * 4] = (float)(c & 31), ub[i * 4 + 1] = (float)((c >> 5) & 31), ub[i * 4 + 2] = (float)((c >> 10) & 31), ub[i * 4 + 3] = 0;
    }
    ub[128] = f.disp3d & 4 ? (float)f.alpha_ref : -1.0f, ub[129] = f.disp3d & 2 ? 1.0f : 0.0f, ub[130] = ub[131] = 0;
}
// whether there is anything in it: with no polygons, what it's cleared to is still seen unless it's clear
inline bool any(const Frame3D &f) { return f.npolys > 0 || (f.clear_alpha & 31); }
// what the picture is cleared to
inline void clear_of(const Frame3D &f, float color[4], float *depth) {
    const u32 cc = f.clear_color;
    color[0] = (cc & 31) / 31.0f, color[1] = ((cc >> 5) & 31) / 31.0f, color[2] = ((cc >> 10) & 31) / 31.0f, color[3] = (f.clear_alpha & 31) / 31.0f;
    *depth = f.wbuf ? 1.0f : std::min(((f.clear_depth & 0x7fff) * 0x200 + 0x1ff) / (float)0xffffff, 1.0f);
}

}  // namespace ds::draw3d
