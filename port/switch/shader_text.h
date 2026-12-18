// The texts of the shaders that don't depend on what a game draws, and the changes this port makes to shadergen's GLSL: here so that
// gl_backend.cpp and tools/switch/fixed_shaders.cpp (a program for the PC) write the same bytes. With the deko3d build nothing is compiled
// on the console: a shader is found by the hash of its text among the ones the PC compiled (dkgl.cpp, tools/switch/dk_shaders.py), so a
// change of one character here is another shader.
#pragma once
#include <string>

namespace shader_text {
// the GLSL shadergen writes for GX2, as GL wants it
inline std::string for_gl(std::string s, bool fragment, bool gl45) {
    if (!gl45) {
        const size_t v = s.find("#version 450");
        if (v != std::string::npos) s.replace(v, 12, "#version 430");
    }
    if (fragment) {
        const std::string from = "layout(binding = 0, std140) uniform Uni";
        const size_t u = s.find(from);
        if (u != std::string::npos) s.replace(u, from.size(), "layout(binding = 1, std140) uniform Uni");
    }
    return s;
}

// the pass-through vertex shader's position: y as the PICA has it (GX2's window goes down), and depth from 0..w to GL's -w..w.
// False: the line isn't there (shadergen changed).
// The PICA clips a vertex by its own z (-w to 0) and then clamps the depth it makes of it (z / w * scale + offset) to 0..1, each pixel's
// (raster.cpp does the same); GL clips by the depth made. Holding a vertex's depth in range instead is wrong for a triangle that crosses
// the range: tried for a day, a plane one game draws past the far end showed through its ground in stripes (console, 2026-12-05).
inline bool passthrough_position(std::string &s) {
    const std::string from = "gl_Position = vec4(aPos.x, -aPos.y, aPos.z * uDraw.x + uDraw.y * aPos.w, aPos.w);";
    const size_t p = s.find(from);
    if (p == std::string::npos) return false;
    s.replace(p, from.size(), "gl_Position = vec4(aPos.x, aPos.y, 2.0 * (aPos.z * uDraw.x + uDraw.y * aPos.w) - aPos.w, aPos.w);");
    return true;
}

// a vertex stage as a separable program: GL wants gl_PerVertex declared for that
inline std::string separable_vs(std::string s) {
    const size_t nl = s.find('\n');
    if (nl != std::string::npos) s.insert(nl + 1, "out gl_PerVertex { vec4 gl_Position; };\n");
    return s;
}

inline const char *const present_vs = R"(#version 430
layout(location = 0) out vec2 vUv;
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    vUv = vec2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);  // (0, 0) the screen's top left
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
// the same for the screens a layout places (gl_present only): the picture turned by the presenting block's last number, in quarter
// turns clockwise (a layout's screen for the console held upright). Its own block name: the fragment shaders declare the block shorter
inline const char *const present_vs_turn = R"(#version 430
layout(location = 0) out vec2 vUv;
layout(std140, binding = 2) uniform PresentTurn { ivec4 vP; ivec4 vQ; };
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    vUv = vec2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);  // (0, 0) the screen's top left
    for (int i = 0; i < (vQ.w & 3); i++) p = vec2(p.y, -p.x);
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
inline const char *const present_fs_gpu = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
// out_w, out_h, flip, screen width (lines shown); the image's scale; the pixel and the line the screen starts at in the image
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; int uX; int uL; };
void main() {
    float fx = vUv.x * float(uP.w) + float(uL), fy = vUv.y * 240.0;  // the screen's pixel, in fractions (a line shows 240 pixels)
    float col = float(uX + 240) - fy;
    float y = uP.z != 0 ? float(uP.y) - fx : fx;
    float row = float(uP.y) - y;
    ivec2 t = clamp(ivec2(vec2(col, row) * float(uS)), ivec2(0), ivec2(uP.x, uP.y) * uS - 1);
    FragColor = vec4(texelFetch(uTex, t, 0).rgb, 1.0);
}
)";
inline const char *const present_fs_cpu = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; };  // width, 240
void main() {
    ivec2 p = clamp(ivec2(vUv * vec2(uP.xy)), ivec2(0), uP.xy - 1);
    FragColor = vec4(texelFetch(uTex, p, 0).rgb, 1.0);
}
)";
// A screen enlarged by AMD's FidelityFX Super Resolution 1 (its edge-adaptive upscale, EASU, then its sharpening, RCAS), written here as
// two fragment shaders, and a lighter one of a single pass. FSR 1: Copyright (c) 2021 Advanced Micro Devices, Inc., MIT licence
// (THIRD_PARTY_LICENSES.md).
// They work in the display image's own pixels, which lie on their side: the filter is the same whichever way the picture is turned, and
// turning each of the 12 reads was two thirds of the work (1400 instructions a pixel on the Switch's GPU, 2026-12-16). uA: where the
// screen's top left corner is in the image, and 1 over the image's size; uB: the way along the screen's width and down its height, whole.
#define FSR_BLOCK R"(layout(std140, binding = 2) uniform Fsr { vec4 uA; ivec4 uQ; vec4 uR; vec4 uB; };
)"
#define FSR_EDGE R"(void edge(inout vec2 dir, inout float len, float w, float a, float b, float c, float d, float e) {
    float lx = max(abs(d - c), abs(c - b)), dx = d - b;
    dir.x += dx * w;
    lx = clamp(abs(dx) / max(lx, 1e-5), 0.0, 1.0);
    len += lx * lx * w;
    float ly = max(abs(e - c), abs(c - a)), dy = e - a;
    dir.y += dy * w;
    ly = clamp(abs(dy) / max(ly, 1e-5), 0.0, 1.0);
    len += ly * ly * w;
}
)"
// (the filter's shape along the edge: ax and ay, a step of a pixel across and down in its axes; v0, the first pixel's place; lob, clp)
#define FSR_SHAPE R"(    float d2 = dot(dir, dir);
    dir = d2 < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir * inversesqrt(d2);
    len = len * 0.5;
    len *= len;
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 - 0.29 * len, clp = 1.0 / lob;
    vec2 ax = vec2(dir.x, -dir.y) * len2, ay = dir.yx * len2, v0 = -pp.x * ax - pp.y * ay;
)"
// Each pixel is made of the 12 around its place, weighed along the edge there.
inline const char *const fsr_easu_fs = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
)" FSR_BLOCK FSR_EDGE R"(float luma(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }
void tap(inout vec4 sum, vec2 v, float lob, float clp, vec3 c) {
    float d2 = min(dot(v, v), clp);
    float wb = 0.4 * d2 - 1.0, wa = lob * d2 - 1.0;
    float w = (1.5625 * (wb * wb) - 0.5625) * (wa * wa);
    sum += vec4(c * w, w);
}
#define PX(x, y) textureLodOffset(uTex, at, 0.0, ivec2(x, y)).rgb
void main() {
    vec2 pp = uA.xy + vUv.x * uB.xy + vUv.y * uB.zw - 0.5, fp = floor(pp);
    pp -= fp;
    vec2 at = (fp + 0.5) * uA.zw;
    vec3 b = PX(0, -1), c = PX(1, -1);
    vec3 e = PX(-1, 0), f = PX(0, 0), g = PX(1, 0), h = PX(2, 0);
    vec3 i = PX(-1, 1), j = PX(0, 1), k = PX(1, 1), l = PX(2, 1);
    vec3 n = PX(0, 2), o = PX(1, 2);
    float bL = luma(b), cL = luma(c), eL = luma(e), fL = luma(f), gL = luma(g), hL = luma(h);
    float iL = luma(i), jL = luma(j), kL = luma(k), lL = luma(l), nL = luma(n), oL = luma(o);
    vec2 dir = vec2(0.0);
    float len = 0.0;
    edge(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);
    edge(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);
    edge(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);
    edge(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);
)" FSR_SHAPE R"(    vec2 r1 = v0 + ay, r2 = r1 + ay, rm = v0 - ay, ax2 = ax + ax;
    vec4 sum = vec4(0.0);
    tap(sum, rm, lob, clp, b);
    tap(sum, rm + ax, lob, clp, c);
    tap(sum, v0 - ax, lob, clp, e);
    tap(sum, v0, lob, clp, f);
    tap(sum, v0 + ax, lob, clp, g);
    tap(sum, v0 + ax2, lob, clp, h);
    tap(sum, r1 - ax, lob, clp, i);
    tap(sum, r1, lob, clp, j);
    tap(sum, r1 + ax, lob, clp, k);
    tap(sum, r1 + ax2, lob, clp, l);
    tap(sum, r2, lob, clp, n);
    tap(sum, r2 + ax, lob, clp, o);
    vec3 lo = min(min(f, g), min(j, k)), hi = max(max(f, g), max(j, k));
    FragColor = vec4(clamp(sum.rgb / sum.w, lo, hi), 1.0);
}
)";
// The second: that picture (its rows go up) placed in the window, sharpened. uR: its size, and how much (0 to 1)
inline const char *const fsr_rcas_fs = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
)" FSR_BLOCK R"(void main() {
    ivec2 n = ivec2(uR.xy) - 1, p = clamp(ivec2(vec2(vUv.x, 1.0 - vUv.y) * uR.xy), ivec2(0), n);
    ivec2 m = max(p - 1, ivec2(0)), q = min(p + 1, n);
    vec3 b = texelFetch(uTex, ivec2(p.x, m.y), 0).rgb, d = texelFetch(uTex, ivec2(m.x, p.y), 0).rgb, e = texelFetch(uTex, p, 0).rgb;
    vec3 f = texelFetch(uTex, ivec2(q.x, p.y), 0).rgb, h = texelFetch(uTex, ivec2(p.x, q.y), 0).rgb;
    vec3 lo = min(min(b, d), min(f, h)), hi = max(max(b, d), max(f, h));
    vec3 at_min = min(lo, e) / max(4.0 * hi, vec3(1e-5)), at_max = (1.0 - max(hi, e)) / min(4.0 * lo - 4.0, vec3(-1e-5));
    vec3 l3 = max(-at_min, at_max);
    float lobe = max(-0.1875, min(max(l3.r, max(l3.g, l3.b)), 0.0)) * uR.z;
    FragColor = vec4(((b + d + f + h) * lobe + e) / (4.0 * lobe + 1.0), 1.0);
}
)";
// The lighter one, straight into the window: the same filter along the edge, for the green alone (four reads of four pixels), and the plain
// enlarged colour (one read) moved by what the green moved; where there is no edge, that colour and nothing more. uR.z: the sharpening
inline const char *const fsr_light_fs = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
)" FSR_BLOCK FSR_EDGE R"(void taps(inout vec2 sum, vec4 x, vec4 y, float lob, float clp, vec4 c) {
    vec4 d2 = min(x * x + y * y, vec4(clp));
    vec4 wb = 0.4 * d2 - 1.0, wa = lob * d2 - 1.0;
    vec4 w = (1.5625 * (wb * wb) - 0.5625) * (wa * wa);
    sum += vec2(dot(c, w), dot(vec4(1.0), w));
}
void main() {
    vec2 at = uA.xy + vUv.x * uB.xy + vUv.y * uB.zw, pp = at - 0.5, fp = floor(pp);
    pp -= fp;
    vec3 col = textureLod(uTex, at * uA.zw, 0.0).rgb;
    vec2 q = fp * uA.zw;
    vec4 A = textureGather(uTex, q, 1), B = textureGatherOffset(uTex, q, ivec2(2, 0), 1);
    vec4 C = textureGatherOffset(uTex, q, ivec2(0, 2), 1), D = textureGatherOffset(uTex, q, ivec2(2, 2), 1);
    float f = A.y, g = B.x, j = C.z, k = D.w;
    float lo = min(min(f, g), min(j, k)), hi = max(max(f, g), max(j, k));
    if (hi - lo > 0.03) {
        float b = A.z, c = B.w, e = A.x, h = B.y, i = C.w, l = D.z, n = C.y, o = D.x;
        vec2 dir = vec2(0.0);
        float len = 0.0;
        edge(dir, len, (1.0 - pp.x) * (1.0 - pp.y), b, e, f, g, j);
        edge(dir, len, pp.x * (1.0 - pp.y), c, f, g, h, k);
        edge(dir, len, (1.0 - pp.x) * pp.y, f, i, j, k, n);
        edge(dir, len, pp.x * pp.y, g, j, k, l, o);
    )" FSR_SHAPE R"(        vec2 r1 = v0 + ay, r2 = r1 + ay, rm = v0 - ay;
        const vec4 step4 = vec4(-1.0, 0.0, 1.0, 2.0);
        vec2 sum = vec2(0.0);
        taps(sum, v0.x + step4 * ax.x, v0.y + step4 * ax.y, lob, clp, vec4(e, f, g, h));
        taps(sum, r1.x + step4 * ax.x, r1.y + step4 * ax.y, lob, clp, vec4(i, j, k, l));
        taps(sum, vec4(rm.x, rm.x + ax.x, r2.x, r2.x + ax.x), vec4(rm.y, rm.y + ax.y, r2.y, r2.y + ax.y), lob, clp, vec4(b, c, n, o));
        float y = sum.x / sum.y, mid = (f + g + j + k) * 0.25;
        col += clamp(mid + (y - mid) * uR.z, lo, hi) - col.g;
    }
    FragColor = vec4(clamp(col, 0.0, 1.0), 1.0);
}
)";
// the frontend's menu and frame rate: a 1280x720 picture
inline const char *const overlay_fs = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
void main() { FragColor = texelFetch(uTex, clamp(ivec2(vUv * vec2(1280.0, 720.0)), ivec2(0), ivec2(1279, 719)), 0); }
)";
// a D24S8 depth target as the RGBA8 texture its memory reads as (depth_colour_update): the depth's three bytes, then the stencil
inline const char *const depth_colour_fs = R"(#version 430
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uDepth;
void main() {
    // (from 2^23 up a float is a whole number already, and adding 0.5 would round it up to the next even one: 0xffffff to 0x1000000,
    // whose three bytes are 0, the far plane read as the near one)
    float f = texelFetch(uDepth, ivec2(gl_FragCoord.xy), 0).r * 16777215.0;
    uint d = f < 8388608.0 ? uint(f + 0.5) : min(uint(f), 16777215u);
    FragColor = vec4(0.0, float((d >> 16) & 255u), float((d >> 8) & 255u), float(d & 255u)) / 255.0;
}
)";
inline const char *const stencil_colour_fs = R"(#version 430
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform usampler2D uStencil;
void main() { FragColor = vec4(float(texelFetch(uStencil, ivec2(gl_FragCoord.xy), 0).r) / 255.0, 0.0, 0.0, 0.0); }
)";
// A colour target's pixels from another target's over the same memory (gl_backend.cpp's alias_blit): a pixel of the destination is in an
// 8x8 tile of memory, counted from the source's start; the source has that tile at another place when its width differs. Both are
// drawn S times their size. uA: the source's tiles a row, its height, its tiles in all, S; uB: the destination's tiles a row, its
// height, its first tile's number in the source (negative: it starts before the source).
inline const char *const alias_fs = R"(#version 430
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uSrc;
layout(std140, binding = 2) uniform Alias { ivec4 uA; ivec4 uB; };
void main() {
    ivec2 f = ivec2(gl_FragCoord.xy);
    ivec2 px = f / uA.w, sub = f - px * uA.w;
    int ym = uB.y - 1 - px.y;  // the pixel's row in memory (the texture's rows go up)
    int tile = (ym >> 3) * uB.x + (px.x >> 3) + uB.z;
    if (tile < 0 || tile >= uA.z) discard;
    int ty = tile / uA.x, tx = tile - ty * uA.x;
    ivec2 sp = ivec2(tx * 8 + (px.x & 7), uA.y - 1 - (ty * 8 + (ym & 7)));
    FragColor = texelFetch(uSrc, sp * uA.w + sub, 0);
}
)";
// dkgl.cpp's own (deko3d): a depth and stencil image filled by draws, since nothing else reaches one there. The depth from another
// depth image, or from a colour image holding the same as bytes (uMode.x); the stencil a bit at a time (uMode.y), a fragment discarded
// where the bit is clear. uScale: source texels a destination pixel, and (the depth
// from a depth image) where the source's first one is.
inline const char *const zdepth_fs = R"(#version 430
layout(binding = 0) uniform sampler2D uSrc;
layout(std140, binding = 3) uniform ZBlit { vec4 uScale; ivec4 uMode; };
void main() {
    vec4 t = texelFetch(uSrc, ivec2(gl_FragCoord.xy * uScale.xy + uScale.zw), 0);
    if (uMode.x != 0) {
        vec3 b = floor(t.gba * 255.0 + 0.5);
        gl_FragDepth = (b.x * 65536.0 + b.y * 256.0 + b.z) / 16777215.0;
    } else {
        gl_FragDepth = t.r;
    }
}
)";
inline const char *const zstencil_bytes_fs = R"(#version 430
layout(binding = 0) uniform sampler2D uSrc;
layout(std140, binding = 3) uniform ZBlit { vec4 uScale; ivec4 uMode; };
void main() {
    uint s = uint(texelFetch(uSrc, ivec2(gl_FragCoord.xy * uScale.xy), 0).r * 255.0 + 0.5);
    if ((s & uint(uMode.y)) == 0u) discard;
}
)";
inline const char *const zstencil_fs = R"(#version 430
layout(binding = 0) uniform usampler2D uSrc;
layout(std140, binding = 3) uniform ZBlit { vec4 uScale; ivec4 uMode; };
void main() {
    uint s = texelFetch(uSrc, ivec2(gl_FragCoord.xy * uScale.xy), 0).r;
    if ((s & uint(uMode.y)) == 0u) discard;
}
)";
}  // namespace shader_text
