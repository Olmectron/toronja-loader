#version 450
// A DS screen's pixels as the 2D drew them. Where the 3D picture may take part in a pixel (alpha not 1) and the GPU drew the 3D
// larger (vHi) with something there, the pixel is mixed again with that picture's colour X, as the 2D said how (gpu2d.cpp:
// mix_code):
//   mode 0: X; mode 1: X * k/16 + aux; mode 2: X * ea/16 + aux * (1 - ea/16), ea from the 3D's own alpha
// then the line's master brightness (aux's alpha). Where the larger 3D has nothing, the 2D's own colour: the pixel without the 3D.
layout(location = 0) in vec2 vUv;
layout(location = 1) in float vAlpha;
layout(location = 2) in float vHi;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uScreen;
layout(binding = 1) uniform sampler2D uHi3d;
layout(binding = 2) uniform sampler2D uAux;
void main() {
    vec4 s = texture(uScreen, vUv);
    vec3 c = s.rgb;
    if (vHi > 0.5 && s.a < 0.99) {
        vec4 x = texture(uHi3d, vUv);
        vec4 aux = texture(uAux, vUv);
        int code = int(s.a * 255.0 + 0.5);
        int mode = code & 3;
        float k = float(code >> 2) / 16.0;
        if (x.a > 0.0) {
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
    oColor = vec4(c, vAlpha);
}
