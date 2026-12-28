#version 450
// a DS screen's quad (quads.h): where it goes in the picture, in clip space (y +1 at the top), and the screen's coordinates there (a turned
// layout has them turned); the screen's pixels and how many of the display's each takes; how it is shown; where the larger 3D is
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec4 aPosUv;
layout(location = 1) in vec4 aSize;
layout(location = 2) in vec4 aLook;  // its opacity; the larger 3D is there to use; the plain filter (or 3: to be filtered after); the picture's number
layout(location = 3) in vec4 aHi;
layout(location = 0) out vec2 vUv;
layout(location = 1) out vec4 vSize;
layout(location = 2) out vec4 vLook;
layout(location = 3) out vec2 vHi;
void main() {
    gl_Position = vec4(aPosUv.xy, 0.0, 1.0);
    vUv = aPosUv.zw;
    vSize = aSize;
    vLook = aLook;
    vHi = aHi.xy;
}
