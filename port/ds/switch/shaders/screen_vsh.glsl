#version 450
// a DS screen's quad (present_dk.cpp): where it goes in the picture, in clip space (y +1 at the top), and the screen's coordinates
// there (a turned layout has them turned); its opacity, and whether the larger 3D picture is there to use
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec4 aPosUv;
layout(location = 1) in vec2 aAlphaHi;
layout(location = 0) out vec2 vUv;
layout(location = 1) out float vAlpha;
layout(location = 2) out float vHi;
void main() {
    gl_Position = vec4(aPosUv.xy, 0.0, 1.0);
    vUv = aPosUv.zw;
    vAlpha = aAlphaHi.x;
    vHi = aAlphaHi.y;
}
