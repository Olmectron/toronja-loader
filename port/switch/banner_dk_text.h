// The shaders of the start screen's banner when the GPU draws it (banner_dk.cpp), as texts: compiled on the PC with the build's other
// fixed shaders (tools/switch/fixed_shaders.cpp writes them out, tools/switch/dk_shaders.py fixed compiles them into port/switch/dksh)
// and found in the NRO by the hash of the text.
#pragma once

namespace banner_text {

// the screen's own picture (its background, the game's name, the buttons): one triangle over all of it
inline const char *const canvas_vs = R"(#version 450
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) out vec2 vUv;
void main() {
    vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);
    vUv = vec2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);
    gl_Position = vec4(p, 0.0, 1.0);
}
)";
inline const char *const canvas_fs = R"(#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uTex;
void main() { oColor = vec4(texture(uTex, vUv).rgb, 1.0); }
)";

// the model: every vertex comes placed and lit by the CPU (banner3d.h, as its software drawing has them)
inline const char *const model_vs = R"(#version 450
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec4 aPrimary;
layout(location = 3) in vec4 aSecondary;
layout(location = 4) in vec4 aUv01;
layout(location = 5) in vec2 aUv2;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec4 vPrimary;
layout(location = 2) out vec4 vSecondary;
layout(location = 3) out vec4 vUv01;
layout(location = 4) out vec2 vUv2;
void main() {
    gl_Position = vec4(aPos, 1.0);
    vColor = aColor; vPrimary = aPrimary; vSecondary = aSecondary; vUv01 = aUv01; vUv2 = aUv2;
}
)";

// a material as the 3DS evaluates one: up to three textures, then the six combiner stages with their constants and the combiner
// buffer (a stage late), then the alpha test. The same sums as banner3d.h's Render.
inline const char *const model_fs = R"(#version 450
layout(location = 0) in vec4 vColor;
layout(location = 1) in vec4 vPrimary;
layout(location = 2) in vec4 vSecondary;
layout(location = 3) in vec4 vUv01;
layout(location = 4) in vec2 vUv2;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uTex0;
layout(binding = 1) uniform sampler2D uTex1;
layout(binding = 2) uniform sampler2D uTex2;
layout(std140, binding = 0) uniform Material {
    ivec4 uSrcRgb[6];
    ivec4 uOpRgb[6];
    ivec4 uSrcA[6];
    ivec4 uOpA[6];
    ivec4 uComb[6];   // colour's way, alpha's way, into the buffer: colour, alpha
    vec4 uScale[6];   // colour's, alpha's
    vec4 uConst[6];
    vec4 uBuffer;
    ivec4 uMisc;      // stages, alpha test on, its comparison, what to compare with
    ivec4 uHas;       // a texture in each unit
};
vec4 gTex0, gTex1, gTex2, gPrev, gBuf, gKept;
vec4 source(int s, vec4 k) {
    if (s == 0) return vColor;
    if (s == 1) return vPrimary;
    if (s == 2) return vSecondary;
    if (s == 3) return gTex0;
    if (s == 4) return gTex1;
    if (s == 5) return gTex2;
    if (s == 13) return gBuf;
    if (s == 14) return k;
    return gPrev;
}
vec3 operandRgb(int op, vec4 c) {
    if (op == 0) return c.rgb;
    if (op == 1) return vec3(1.0) - c.rgb;
    if (op == 2) return vec3(c.a);
    if (op == 3) return vec3(1.0 - c.a);
    if (op == 4) return vec3(c.r);
    if (op == 5) return vec3(1.0 - c.r);
    if (op == 8) return vec3(c.g);
    if (op == 9) return vec3(1.0 - c.g);
    if (op == 12) return vec3(c.b);
    if (op == 13) return vec3(1.0 - c.b);
    return c.rgb;
}
float operandA(int op, vec4 c) {
    if (op == 0) return c.a;
    if (op == 1) return 1.0 - c.a;
    if (op == 2) return c.r;
    if (op == 3) return 1.0 - c.r;
    if (op == 4) return c.g;
    if (op == 5) return 1.0 - c.g;
    if (op == 6) return c.b;
    if (op == 7) return 1.0 - c.b;
    return c.a;
}
vec3 combine3(int m, vec3 x, vec3 y, vec3 z) {
    if (m == 0) return x;
    if (m == 1) return x * y;
    if (m == 2) return x + y;
    if (m == 3) return x + y - vec3(0.5);
    if (m == 4) return x * z + y * (vec3(1.0) - z);
    if (m == 5) return x - y;
    if (m == 6 || m == 7) return vec3(4.0 * dot(x - vec3(0.5), y - vec3(0.5)));
    if (m == 8) return x * y + z;
    if (m == 9) return (x + y) * z;
    return x;
}
float combine1(int m, float x, float y, float z) {
    if (m == 0) return x;
    if (m == 1) return x * y;
    if (m == 2) return x + y;
    if (m == 3) return x + y - 0.5;
    if (m == 4) return x * z + y * (1.0 - z);
    if (m == 5) return x - y;
    if (m == 8) return x * y + z;
    if (m == 9) return (x + y) * z;
    return x;
}
void stage(ivec4 srcRgb, ivec4 opRgb, ivec4 srcA, ivec4 opA, ivec4 comb, vec4 scale, vec4 k) {
    vec3 rgb = combine3(comb.x, operandRgb(opRgb.x, source(srcRgb.x, k)), operandRgb(opRgb.y, source(srcRgb.y, k)),
                        operandRgb(opRgb.z, source(srcRgb.z, k)));
    float a = combine1(comb.y, operandA(opA.x, source(srcA.x, k)), operandA(opA.y, source(srcA.y, k)),
                       operandA(opA.z, source(srcA.z, k)));
    gPrev = clamp(vec4(rgb * scale.x, a * scale.y), 0.0, 1.0);
    gBuf = gKept;
    if (comb.z != 0) gKept.rgb = gPrev.rgb;
    if (comb.w != 0) gKept.a = gPrev.a;
}
void main() {
    gTex0 = uHas.x != 0 ? texture(uTex0, vUv01.xy) : vec4(1.0);
    gTex1 = uHas.y != 0 ? texture(uTex1, vUv01.zw) : vec4(1.0);
    gTex2 = uHas.z != 0 ? texture(uTex2, vUv2) : vec4(1.0);
    gPrev = vec4(0.0, 0.0, 0.0, 1.0);
    gBuf = uBuffer;
    gKept = uBuffer;
    if (uMisc.x > 0) stage(uSrcRgb[0], uOpRgb[0], uSrcA[0], uOpA[0], uComb[0], uScale[0], uConst[0]);
    if (uMisc.x > 1) stage(uSrcRgb[1], uOpRgb[1], uSrcA[1], uOpA[1], uComb[1], uScale[1], uConst[1]);
    if (uMisc.x > 2) stage(uSrcRgb[2], uOpRgb[2], uSrcA[2], uOpA[2], uComb[2], uScale[2], uConst[2]);
    if (uMisc.x > 3) stage(uSrcRgb[3], uOpRgb[3], uSrcA[3], uOpA[3], uComb[3], uScale[3], uConst[3]);
    if (uMisc.x > 4) stage(uSrcRgb[4], uOpRgb[4], uSrcA[4], uOpA[4], uComb[4], uScale[4], uConst[4]);
    if (uMisc.x > 5) stage(uSrcRgb[5], uOpRgb[5], uSrcA[5], uOpA[5], uComb[5], uScale[5], uConst[5]);
    if (uMisc.y != 0) {
        int alpha = int(gPrev.a * 255.0 + 0.5);
        int than = uMisc.w;
        bool pass = true;
        if (uMisc.z == 0) pass = false;
        else if (uMisc.z == 2) pass = alpha == than;
        else if (uMisc.z == 3) pass = alpha != than;
        else if (uMisc.z == 4) pass = alpha < than;
        else if (uMisc.z == 5) pass = alpha <= than;
        else if (uMisc.z == 6) pass = alpha > than;
        else if (uMisc.z == 7) pass = alpha >= than;
        if (!pass) discard;
    }
    oColor = gPrev;
}
)";

}  // namespace banner_text
