#version 450
// A DS screen's pixels as the 2D drew them. Where the 3D picture may take part in a pixel (alpha not 1) and the GPU drew the 3D
// larger (vLook.y) with something there, the pixel is mixed again with that picture's colour X, as the 2D said how (gpu2d.cpp:
// mix_code):
//   mode 0: X; mode 1: X * k/16 + aux; mode 2: X * ea/16 + aux * (1 - ea/16), ea from the 3D's own alpha
// (then each pixel of the window is the mean of the DS's pixels it covers: up to four, where it falls across their edges)
// then the line's master brightness (aux's alpha). Where the larger 3D has nothing, the 2D's own colour: the pixel without the 3D.
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 2) in vec4 vLook;
layout(location = 3) in vec2 vHi;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uScreen;
layout(binding = 1) uniform sampler2D uHi3d;
layout(binding = 2) uniform sampler2D uAux;
vec4 pixel(ivec2 p, vec4 x) {  // (alpha: how much of it is the 3D)
    p = clamp(p, ivec2(0), ivec2(vSize.xy) - 1);
    float own = 0.0;
    vec4 s = texelFetch(uScreen, p, 0);
    vec3 c = s.rgb;
    if (vLook.y > 0.5 && s.a < 0.99) {
        vec4 aux = texelFetch(uAux, p, 0);
        int code = int(s.a * 255.0 + 0.5);
        int mode = code & 3;
        float k = float(code >> 2) / 16.0;
        if (x.a > 0.0) {
            own = 1.0;
            if (mode == 0) {
                c = x.rgb;
            } else if (mode == 1) {
                c = min(x.rgb * k + aux.rgb, vec3(1.0));
            } else {
                float ea = floor((floor(x.a * 31.0 + 0.5) + 1.0) * 0.5) / 16.0;
                c = min(x.rgb * ea + aux.rgb * (1.0 - ea), vec3(1.0));
            }
            int mb = int(aux.a * 255.0 + 0.5);
            float f = float(mb & 31) / 16.0;
            int m = mb >> 5;
            if (m == 1) c += (vec3(1.0) - c) * f;
            else if (m == 2) c -= c * f;
        }
    }
    return vec4(c, own);
}
void main() {
    vec2 at = vUv * vSize.xy, f = clamp(fwidth(at), vec2(1e-4), vec2(1.0)), to = at + f * 0.5, b = floor(to);
    vec2 s = b - 1.0 + min((to - b) / f, vec2(1.0)), i = floor(s + 0.001), t = clamp(s - i, vec2(0.0), vec2(1.0));
    if (vLook.z > 0.5 && vLook.z < 1.5) i = floor(at - 0.5), t = at - 0.5 - i;  // (smooth: from the middle of each to the next's)
    else if (vLook.z > 1.5) i = floor(at), t = vec2(0.0);                       // (each point the pixel it is in)
    ivec2 p = ivec2(i);
    vec4 x = vLook.y > 0.5 ? texture(uHi3d, vHi) : vec4(0.0);
    vec4 c = pixel(p, x);
    if (t.x > 0.004) c = mix(c, pixel(p + ivec2(1, 0), x), t.x);
    if (t.y > 0.004) {
        vec4 d = pixel(p + ivec2(0, 1), x);
        if (t.x > 0.004) d = mix(d, pixel(p + ivec2(1, 1), x), t.x);
        c = mix(c, d, t.y);
    }
    oColor = vec4(c.rgb, vLook.z > 2.5 ? c.a : vLook.x);
}
