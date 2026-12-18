#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uTex;
layout(std140, binding = 2) uniform Fsr { vec4 uA; ivec4 uQ; vec4 uR; vec4 uB; };
void edge(inout vec2 dir, inout float len, float w, float a, float b, float c, float d, float e) {
    float lx = max(abs(d - c), abs(c - b)), dx = d - b;
    dir.x += dx * w;
    lx = clamp(abs(dx) / max(lx, 1e-5), 0.0, 1.0);
    len += lx * lx * w;
    float ly = max(abs(e - c), abs(c - a)), dy = e - a;
    dir.y += dy * w;
    ly = clamp(abs(dy) / max(ly, 1e-5), 0.0, 1.0);
    len += ly * ly * w;
}
float luma(vec3 c) { return c.b * 0.5 + (c.r * 0.5 + c.g); }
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
    float d2 = dot(dir, dir);
    dir = d2 < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir * inversesqrt(d2);
    len = len * 0.5;
    len *= len;
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 - 0.29 * len, clp = 1.0 / lob;
    vec2 ax = vec2(dir.x, -dir.y) * len2, ay = dir.yx * len2, v0 = -pp.x * ax - pp.y * ay;
    vec2 r1 = v0 + ay, r2 = r1 + ay, rm = v0 - ay, ax2 = ax + ax;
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
