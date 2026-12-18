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
void taps(inout vec2 sum, vec4 x, vec4 y, float lob, float clp, vec4 c) {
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
        float d2 = dot(dir, dir);
    dir = d2 < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir * inversesqrt(d2);
    len = len * 0.5;
    len *= len;
    float stretch = 1.0 / max(abs(dir.x), abs(dir.y));
    vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);
    float lob = 0.5 - 0.29 * len, clp = 1.0 / lob;
    vec2 ax = vec2(dir.x, -dir.y) * len2, ay = dir.yx * len2, v0 = -pp.x * ax - pp.y * ay;
        vec2 r1 = v0 + ay, r2 = r1 + ay, rm = v0 - ay;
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
