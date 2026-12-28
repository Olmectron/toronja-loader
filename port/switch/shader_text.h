// The texts of the shaders that don't depend on what a game draws, and the changes this port makes to shadergen's GLSL: here so that
// gl_backend.cpp and tools/switch/fixed_shaders.cpp (a program for the PC) write the same bytes. With the deko3d build nothing is compiled
// on the console: a shader is found by the hash of its text among the ones the PC compiled (dkgl.cpp, tools/switch/dk_shaders.py), so a
// change of one character here is another shader.
#pragma once
#include <algorithm>
#include <string>

namespace shader_text {
// The same fragment shader in fewer instructions (a lit one with six combiners: 193 before, some 140 now), for the consoles whose GPU is
// what holds a game back: shadergen writes for GX2, where these forms cost little. What they work out is the same up to a float's last
// digits:
//  - a vector made of length 1 with one inverse square root, instead of two square roots, a division and a comparison
//  - a light's table read without clamping a place that can't be out of it (the product of two vectors of length 1)
//  - the combiners' limits as the clamp to 0..1 that comes free with an operation: nothing there is under 0 but a subtraction
//  - a light with a direction and no distance arrives with length 1 (gl_backend.cpp, where it fills the lights)
// By its text, so that a text the card kept from an older build is brought up to date too (gl_backend.cpp's lean_step). A text already
// changed comes out as it was.
inline void swap_all(std::string &s, const std::string &from, const std::string &to, size_t at = 0) {
    for (size_t p = at; (p = s.find(from, p)) != std::string::npos; p += to.size()) s.replace(p, from.size(), to);
}
inline std::string unit_scale(const std::string &v) {  // (the 1e-20: a vector of no length stays one)
    return "inversesqrt(" + v + ".x * " + v + ".x + 1e-20 + " + v + ".y * " + v + ".y + " + v + ".z * " + v + ".z)";
}
// Depth first (dkgl.cpp): the fragment shader of a draw with an alpha test that only leaves its depth: the state's own text without its
// colour (the compiler drops what only the colour needed). The test is a hair stricter than the colour's, so a pixel this one keeps is one
// the colour's keeps too, however each was compiled. "": not such a text
inline std::string alpha_only_fs(std::string s) {
    const std::string test = "B = uDepth.z; if (!(A >= B", end = "    FragColor = outc;\n";
    const size_t t = s.find(test), e = s.find(end), d = s.find("discard");
    if (t == s.npos || e == s.npos || e < t || s.find("discard", d + 1) != s.npos || s.find("gl_FragDepth") != s.npos) return "";
    const size_t at = t + test.size();
    s.replace(e, end.size(), "    FragColor = vec4(0.0);\n");
    if (!s.compare(at, 7, " + 1.0)")) s.replace(at, 6, " + 1.002");
    else if (s[at] == ')') s.insert(at, " + 0.002");
    else return "";
    return s;
}

inline std::string lean_fs(std::string s) {
    size_t main_at = s.find("void main() {");
    if (main_at == std::string::npos) return s;
    // the light tables
    const size_t lut = s.find("float lutv(int s, float r, bool absm, bool two) {");
    if (lut != std::string::npos && lut < main_at) {
        const std::string last = "return e.x + e.y * delta; }\n";
        const size_t end = s.find(last, lut);
        if (end == std::string::npos) return s;
        s.replace(lut, end + last.size() - lut,
                  "float lutx(int s, int i, float d) {\n"
                  "    vec4 t = texelFetch(uLut, ivec2(i, s), 0);\n"
                  "    return t.r * 0.99609375 + t.g * 0.00389105 + d * (t.b * 1.9921875 + (t.a * 0.0077821 - 1.0)); }\n"
                  "float lutp(int s, float x) { float f = floor(x); return lutx(s, int(f), x - f); }\n"
                  "float lutn(int s, float x) { float f = floor(x); return lutx(s, int(f) & 255, x - f); }\n");
        const bool bumped = s.find("sn = p;") != std::string::npos;  // (a normal from a texture may be longer than 1)
        for (size_t p = s.find("lutv("); p != std::string::npos; p = s.find("lutv(", p)) {
            const size_t e = s.find(')', p);
            std::string a[4];
            int n = 0;
            for (size_t q = p + 5; q < e && n < 4; q++) {
                if (s[q] == ',') n++;
                else if (s[q] != ' ') a[n] += s[q];
            }
            const bool in = !bumped && (a[1] == "lin0" || a[1] == "lin1" || a[1] == "lin2" || a[1] == "lin3");
            std::string x;
            if (a[2] == "true") {
                x = a[3] == "true" ? "abs(" + a[1] + ")" : "max(" + a[1] + ", 0.0)";
                x = in ? x + " * 255.998" : "min(" + x + " * 256.0, 255.998)";
            } else {
                x = in ? a[1] + " * 127.999" : "clamp(" + a[1] + " * 128.0, -128.0, 127.999)";
            }
            s.replace(p, e + 1 - p, (a[2] == "true" ? "lutp(" : "lutn(") + a[0] + ", " + x + ")");
        }
        main_at = s.find("void main() {");
    }
    // vectors of length 1
    swap_all(s, "{ float d = length(ln); ln = d > 0.0 ? ln * (1.0 / d) : vec3(0.0, 0.0, 1.0); }", "ln *= " + unit_scale("ln") + ";", main_at);
    swap_all(s, "{ float d = length(lt); lt = d > 0.0 ? lt * (1.0 / d) : vec3(1.0, 0.0, 0.0); }", "lt *= " + unit_scale("lt") + ";", main_at);
    swap_all(s, "float vl = length(view); vec3 nv = vl > 0.0 ? view * (1.0 / vl) : view;", "vec3 nv = view * " + unit_scale("view") + ";", main_at);
    swap_all(s, "float hl = length(hv); vec3 nh = hl > 0.0 ? hv * (1.0 / hl) : hv;", "vec3 nh = hv * " + unit_scale("hv") + ";", main_at);
    const std::string len = "      float len = length(lv); if (len > 0.0) lv = lv * (1.0 / len);\n";
    for (size_t p = s.find(len, main_at); p != std::string::npos; p = s.find(len, p)) {
        const size_t next = s.find("{ // light ", p), dist = s.find(".att.x * len", p);
        const bool by_distance = dist != std::string::npos && (next == std::string::npos || dist < next);
        const bool direction = p >= 6 && s.compare(p - 6, 6, ".xyz;\n") == 0;  // (a light with a place: "+ view;")
        std::string to;
        if (by_distance) to = "      float len = length(lv); lv *= " + unit_scale("lv") + ";\n";
        else if (!direction) to = "      lv *= " + unit_scale("lv") + ";\n";
        s.replace(p, len.size(), to);
        p += to.size();
    }
    swap_all(s, "dp = (dp > 0.0 ? dp : 0.0);", "dp = max(dp, 0.0);", main_at);
    // the combiners
    const size_t stages = s.find("vec4 outc = uTevInit[0]", main_at);
    if (stages == std::string::npos) return s;
    swap_all(s, "cs0 * cs2 + cs1 * (1.0 - cs2)", "(cs0 - cs1) * cs2 + cs1", stages);
    swap_all(s, "as0 * as2 + as1 * (1.0 - as2)", "(as0 - as1) * as2 + as1", stages);
    auto limit = [](std::string &l, const std::string &open, const std::string &open_to, const std::string &close) {
        for (size_t q = l.find(open); q != std::string::npos; q = l.find(open, q + 1)) {
            const size_t c = l.find(close, q);
            if (c == std::string::npos) return;
            l.replace(c, close.size(), ", 0.0, 1.0)");
            l.replace(q, open.size(), open_to);
        }
    };
    for (size_t p = stages; p < s.size();) {
        const size_t e = std::min(s.find('\n', p), s.size());
        std::string l = s.substr(p, e - p);
        limit(l, "min(", "clamp(", ", vec3(1.0))");
        limit(l, "min(", "clamp(", ", 1.0)");
        limit(l, "= max(", "= clamp(", ", vec3(0.0))");
        limit(l, "= max(", "= clamp(", ", 0.0)");
        s.replace(p, e - p, l);
        p += l.size() + 1;
    }
    // the alpha test, against a whole number: the rounding is in the comparison
    const std::string test = "float A = floor(outc.a * 255.0 + 0.5), B = uDepth.z; if (!(";
    const size_t t = s.find(test, stages);
    if (t == std::string::npos) return s;
    static const char *const k[4][2] = {{"A >= B", "A >= B"}, {"A > B", "A >= B + 1.0"}, {"A < B", "A < B"}, {"A <= B", "A < B + 1.0"}};
    for (const auto &o : k) {
        const std::string from = std::string(o[0]) + "))";
        if (s.compare(t + test.size(), from.size(), from)) continue;
        s.replace(t, test.size() + from.size(), "float A = outc.a * 255.0 + 0.5, B = uDepth.z; if (!(" + std::string(o[1]) + "))");
        break;
    }
    return s;
}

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
        if (s.find("uCsrc") == std::string::npos) s = lean_fs(std::move(s));  // (not the uber shader: its forms are chosen as it runs)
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

// A filter of port/filters made a fragment shader for a 3DS screen (gl_present): the screen as the GPU drew it, upright, in uNow, at the
// 3DS's own size in uSmall, and the picture before in uBefore (their rows go up). uA: the screen's size and how many of the window's
// pixels one of its is; uR: how much larger uNow is, the picture's number
inline std::string filter_fs(const std::string &text) {
    return R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uNow;
layout(binding = 1) uniform sampler2D uSmall;
layout(binding = 2) uniform sampler2D uBefore;
layout(std140, binding = 2) uniform Fsr { vec4 uA; ivec4 uQ; vec4 uR; vec4 uB; };
#define PICTURE (uA.xy)
#define SCALE (uA.zw)
#define FRAME (uR.y)
vec3 soft(vec2 p) { vec2 q = p / PICTURE; return textureLod(uNow, vec2(q.x, 1.0 - q.y), 0.0).rgb; }
vec3 softer(vec2 p) { vec2 q = p / PICTURE; return textureLod(uSmall, vec2(q.x, 1.0 - q.y), 0.0).rgb; }
vec3 pixel(vec2 p) { return softer(floor(p) + 0.5); }
vec3 before(vec2 p) { vec2 q = (floor(p) + 0.5) / PICTURE; return textureLod(uBefore, vec2(q.x, 1.0 - q.y), 0.0).rgb; }
vec3 sharp(vec2 p) {
    if (uR.x > 1.5) return soft(p);
    vec2 cell = floor(p), d = p - cell - 0.5, flat_part = max(0.5 - 0.5 / SCALE, 0.0);
    return soft(cell + clamp((d - clamp(d, -flat_part, flat_part)) * SCALE, -0.5, 0.5) + 0.5);
}
float bright(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
)" + text + R"(
// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
)";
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
// A screen's pixels put in the window's, whatever the two sizes: each of the window's is the mean of what it covers of the picture
// (read with a linear sampler, 1 to 3 places a side). One for one it is the picture itself; enlarged, its pixels keep hard edges, mixed
// only where one falls across two of the window's; reduced, none is left out. (Until 2026-12-23 one of them was taken and the rest
// skipped: a picture drawn larger than its place in the window looked no better for it.)
#define BOX_FILTER R"(vec2 box_at(vec2 c, vec2 f) { vec2 to = c + f * 0.5, b = floor(to); return b - 0.5 + min((to - b) / f, vec2(1.0)); }
vec3 box_read(sampler2D t, vec2 c, vec2 lo, vec2 hi) {
    vec2 f = max(fwidth(c), vec2(1e-4)), n = clamp(ceil(f - 0.01), vec2(1.0), vec2(3.0)), g = f / n, size = vec2(textureSize(t, 0));
    vec3 sum = vec3(0.0);
    for (float y = 0.5; y < n.y; y += 1.0)
        for (float x = 0.5; x < n.x; x += 1.0) sum += textureLod(t, clamp(box_at(c - f * 0.5 + vec2(x, y) * g, g), lo, hi) / size, 0.0).rgb;
    return sum / (n.x * n.y);
}
)"
inline const char *const present_fs_gpu = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
)" BOX_FILTER R"(// out_w, out_h, flip, screen width (lines shown); the image's scale; the pixel and the line the screen starts at in the image
layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; int uX; int uL; };
void main() {
    float fx = vUv.x * float(uP.w) + float(uL), fy = vUv.y * 240.0;  // the screen's pixel, in fractions (a line shows 240 pixels)
    float col = float(uX + 240) - fy;
    float y = uP.z != 0 ? float(uP.y) - fx : fx;
    float row = float(uP.y) - y, s = float(uS);
    vec2 lo = vec2(float(uX), float(uP.z != 0 ? uL : uP.y - uL - uP.w));  // the screen's own part of the image: nothing beside it is read
    lo = max(lo, vec2(0.0));
    vec2 hi = min(lo + vec2(240.0, float(uP.w)), vec2(uP.xy));
    FragColor = vec4(box_read(uTex, vec2(col, row) * s, lo * s + 0.5, hi * s - 0.5), 1.0);
}
)";
inline const char *const present_fs_cpu = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
)" BOX_FILTER R"(layout(std140, binding = 2) uniform Present { ivec4 uP; int uS; };  // width, 240
void main() { FragColor = vec4(box_read(uTex, vUv * vec2(uP.xy), vec2(0.5), vec2(uP.xy) - 0.5), 1.0); }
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
// the frontend's menu and frame rate: a 1280x720 picture, enlarged to the window's size as the screens are (box_at). What comes out has
// its colour multiplied by its opacity already, or the clear pixels beside a letter, which are black, would darken its edge
inline const char *const overlay_fs = R"(#version 430
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
vec4 px(ivec2 p) { vec4 c = texelFetch(uTex, clamp(p, ivec2(0), ivec2(1279, 719)), 0); return vec4(c.rgb * c.a, c.a); }
void main() {
    vec2 c = vUv * vec2(1280.0, 720.0), f = clamp(fwidth(c), vec2(1e-4), vec2(1.0)), to = c + f * 0.5, b = floor(to);
    vec2 s = b - 1.0 + min((to - b) / f, vec2(1.0)), i = floor(s + 0.001), t = clamp(s - i, vec2(0.0), vec2(1.0));
    ivec2 p = ivec2(i);
    FragColor = mix(mix(px(p), px(p + ivec2(1, 0)), t.x), mix(px(p + ivec2(0, 1)), px(p + ivec2(1, 1)), t.x), t.y);
}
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
