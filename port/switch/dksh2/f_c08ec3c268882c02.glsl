#version 450
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec4 vTc01;
layout(location = 2) in vec4 vTc2w;
layout(location = 5) in vec2 vZw;
layout(location = 0) out vec4 FragColor;
struct Light { vec4 spec0, spec1, diffuse, ambient, pos, spot, att; };
layout(binding = 1, std140) uniform Uni {
    vec4 uDepth;
    ivec4 uScissor;
    vec4 uKonst[6];
    vec4 uTevInit[3];
    vec4 uFogColor;
    vec4 uBorder[3];
    vec4 uShadow;
    vec4 uLscale0, uLscale1, uAmbient;
    Light uLights[8];
    ivec4 uCsrc[6];     // colour sources, then the operation
    ivec4 uCmod[6];     // their modifiers, then the scale
    ivec4 uAsrc[6];     // the same for alpha
    ivec4 uAmod[6];
    ivec4 uStage[6];    // stage number, update rgb, update alpha
    vec4 uTexCoord[3];  // how much of each coordinate set a unit reads, then how much of its texture to use
    vec4 uTexAdd[3];    // what a null texture reads as
    ivec4 uWrap[3];
    ivec4 uUber;        // stages, alpha test function or -1, fog (2: flipped), unit 0 is projected
};
layout(binding = 0) uniform sampler2D t0;
layout(binding = 1) uniform sampler2D t1;
layout(binding = 2) uniform sampler2D t2;
layout(binding = 9) uniform sampler2D uFog;
vec4 prim, fpc, fsc, tx0, tx1, tx2, outc, buf, nxt, K;
vec2 lut_entry(vec4 t) { return vec2(t.r * 0.99609375 + t.g * 0.00389105, (t.b * 0.99609375 + t.a * 0.00389105) * 2.0 - 1.0); }
vec4 source(int s) {
    if (s == 0) return prim;
    if (s == 1) return fpc;
    if (s == 2) return fsc;
    if (s == 3) return tx0;
    if (s == 4) return tx1;
    if (s == 5) return tx2;
    if (s == 13) return buf;
    if (s == 14) return K;
    if (s == 15) return outc;
    return vec4(0.0);
}
vec3 colour_operand(int s, int m) {
    vec4 v = source(s);
    vec3 r = v.rgb;
    int which = m & 14;
    if (which == 2) r = v.aaa;
    else if (which == 4) r = v.rrr;
    else if (which == 8) r = v.ggg;
    else if (which == 12) r = v.bbb;
    return (m & 1) != 0 ? 1.0 - r : r;
}
float alpha_operand(int s, int m) {
    vec4 v = source(s);
    int which = (m >> 1) & 3;
    float r = v.a;
    if (which == 1) r = v.r;
    else if (which == 2) r = v.g;
    else if (which == 3) r = v.b;
    return (m & 1) != 0 ? 1.0 - r : r;
}
vec3 combine_colour(int op, vec3 a, vec3 b, vec3 c) {
    if (op == 1) return a * b;
    if (op == 2) return min(a + b, vec3(1.0));
    if (op == 3) return clamp(a + b - 0.50196, 0.0, 1.0);
    if (op == 4) return a * c + b * (1.0 - c);
    if (op == 5) return max(a - b, vec3(0.0));
    if (op == 6 || op == 7) return vec3(clamp(4.0 * dot(a - 0.50196, b - 0.50196), 0.0, 1.0));
    if (op == 8) return min(a * b + c, vec3(1.0));
    if (op == 9) return min(a + b, vec3(1.0)) * c;
    return a;
}
float combine_alpha(int op, float a, float b, float c) {
    if (op == 1) return a * b;
    if (op == 2) return min(a + b, 1.0);
    if (op == 3) return clamp(a + b - 0.50196, 0.0, 1.0);
    if (op == 4) return a * c + b * (1.0 - c);
    if (op == 5) return max(a - b, 0.0);
    if (op == 6 || op == 7) return 0.0;
    if (op == 8) return min(a * b + c, 1.0);
    if (op == 9) return min(a + b, 1.0) * c;
    return a;
}
void stage(int i) {
    K = uKonst[uStage[i].x];
    vec3 r = combine_colour(uCsrc[i].w, colour_operand(uCsrc[i].x, uCmod[i].x), colour_operand(uCsrc[i].y, uCmod[i].y), colour_operand(uCsrc[i].z, uCmod[i].z));
    float a = uCsrc[i].w == 7 ? r.x : combine_alpha(uAsrc[i].w, alpha_operand(uAsrc[i].x, uAmod[i].x), alpha_operand(uAsrc[i].y, uAmod[i].y), alpha_operand(uAsrc[i].z, uAmod[i].z));
    if (uCmod[i].w != 1) r = min(r * float(uCmod[i].w), vec3(1.0));
    if (uAmod[i].w != 1) a = min(a * float(uAmod[i].w), 1.0);
    outc = vec4(r, a);
    buf = nxt;
    if (uStage[i].y != 0) nxt.rgb = outc.rgb;
    if (uStage[i].z != 0) nxt.a = outc.a;
}
vec4 sampled(int i, vec2 uv, vec4 t) {
    bool border = (uWrap[i].x == 1 && (uv.x < 0.0 || uv.x >= 1.0)) || (uWrap[i].x == 5 && uv.x >= 1.0) ||
                  (uWrap[i].y == 1 && (uv.y < 0.0 || uv.y >= 1.0)) || (uWrap[i].y == 5 && uv.y >= 1.0);
    return border ? uBorder[i] : t * uTexCoord[i].w + uTexAdd[i];
}
void main() {
    prim = clamp(vColor, 0.0, 1.0);
    fpc = fsc = vec4(0.0);
    vec2 c0 = vTc01.xy, c1 = vTc01.zw, c2 = vTc2w.xy;
    vec2 u0 = c0 * uTexCoord[0].x + c1 * uTexCoord[0].y + c2 * uTexCoord[0].z;
    if (uUber.w != 0) u0 = u0 * (1.0 / vTc2w.z);
    vec2 u1 = c0 * uTexCoord[1].x + c1 * uTexCoord[1].y + c2 * uTexCoord[1].z;
    vec2 u2 = c0 * uTexCoord[2].x + c1 * uTexCoord[2].y + c2 * uTexCoord[2].z;
    tx0 = tx1 = tx2 = vec4(0.0);
    tx0 = sampled(0, u0, texture(t0, u0));
    tx1 = sampled(1, u1, texture(t1, u1));
    tx2 = sampled(2, u2, texture(t2, u2));
    outc = uTevInit[0]; buf = uTevInit[1]; nxt = uTevInit[2];
    if (uUber.x > 0) stage(0);
    if (uUber.x > 1) stage(1);
    if (uUber.x > 2) stage(2);
    if (uUber.x > 3) stage(3);
    if (uUber.x > 4) stage(4);
    if (uUber.x > 5) stage(5);
    if (uUber.y >= 0) {
        float A = floor(outc.a * 255.0 + 0.5), B = uDepth.z;
        int f = uUber.y;
        bool pass = f == 1 || (f == 2 && A == B) || (f == 3 && A != B) || (f == 4 && A < B) || (f == 5 && A <= B) || (f == 6 && A > B) || (f == 7 && A >= B);
        if (!pass) discard;
    }
    if (uUber.z != 0) {
        float zd = clamp(vZw.x / vZw.y * uDepth.x + uDepth.y, 0.0, 1.0);
        float fi = (uUber.z == 2 ? 1.0 - zd : zd) * 128.0, fl = clamp(floor(fi), 0.0, 127.0);
        vec2 fe = lut_entry(texelFetch(uFog, ivec2(int(fl), 0), 0));
        float ff = clamp(fe.x + fe.y * (fi - fl), 0.0, 1.0);
        outc.rgb = ff * outc.rgb + (1.0 - ff) * uFogColor.rgb;
    }
    FragColor = outc;
}
