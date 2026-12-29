#version 450
// How the 3D takes part in a DS screen's pixels, told so that its neighbours can be averaged by the GPU's own linear filter
// (quick_fsh.glsl): from the 2D's codes (screen_fsh.glsl: modes and brightness), with X the larger 3D's colour and ea its alpha in 16ths,
//   the pixel = X * (a.a + b.a * ea) + a.rgb - b.rgb * ea
// This one is a, and mix_b_fsh.glsl b: drawn at the DS's own size, once a picture
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uScreen;
layout(binding = 2) uniform sampler2D uAux;
void main() {
    ivec2 p = ivec2(vUv * vSize.xy);
    vec4 s = texelFetch(uScreen, p, 0), aux = texelFetch(uAux, p, 0);
    if (s.a >= 0.99) {
        oColor = vec4(s.rgb, 0.0);
    } else {
        int code = int(s.a * 255.0 + 0.5), mb = int(aux.a * 255.0 + 0.5), mode = code & 3, m = mb >> 5;
        float f = float(mb & 31) / 16.0, keep = m == 1 || m == 2 ? 1.0 - f : 1.0, add = m == 1 ? f : 0.0;
        oColor = vec4((mode == 0 ? vec3(0.0) : aux.rgb * keep) + add, mode == 0 ? keep : mode == 1 ? float(code >> 2) / 16.0 * keep : 0.0);
    }
}
