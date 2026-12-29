#version 450
// A DS screen in the picture, as screen_fsh.glsl puts it there (the same places and the same means of the pixels under each of the
// window's, for the plain filters), with the sums for each of the DS's pixels done before (mix_a_fsh.glsl): two or three readings in
// place of nine, and no pixel worked out four times. On a Switch 1 at 1080 lines that was most of the GPU's time.
// vSize.zw: 1 / the size of the textures, which is more than the screen's own (vSize.xy)
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 2) in vec4 vLook;
layout(location = 3) in vec2 vHi;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uScreen;  // (linear, all of them)
layout(binding = 1) uniform sampler2D uHi3d;
layout(binding = 2) uniform sampler2D uMixA;
layout(binding = 3) uniform sampler2D uMixB;
void main() {
    vec2 at = vUv * vSize.xy, to;
    if (vLook.z < 0.5) {  // (each point the mean of the pixels it covers)
        vec2 f = clamp(fwidth(at), vec2(1e-4), vec2(1.0)), e = at + f * 0.5, b = floor(e);
        to = b - 0.5 + min((e - b) / f, vec2(1.0));
    } else if (vLook.z < 1.5) {  // (smooth: from the middle of each to the next's)
        to = at;
    } else {  // (each point the pixel it is in)
        to = floor(at) + 0.5;
    }
    to = clamp(to, vec2(0.5), vSize.xy - 0.5) * vSize.zw;
    vec4 x = vLook.y > 0.5 ? textureLod(uHi3d, vHi, 0.0) : vec4(0.0);
    vec3 c;
    if (x.a > 0.0) {
        vec4 a = textureLod(uMixA, to, 0.0), b = textureLod(uMixB, to, 0.0);
        float ea = floor((floor(x.a * 31.0 + 0.5) + 1.0) * 0.5) / 16.0;
        c = min(x.rgb * (a.a + b.a * ea) + a.rgb - b.rgb * ea, vec3(1.0));
    } else {
        c = textureLod(uScreen, to, 0.0).rgb;
    }
    oColor = vec4(c, vLook.x);
}
