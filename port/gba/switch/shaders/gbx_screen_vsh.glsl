#version 450
// the game's picture as a quad: where it goes in clip space (y +1 at the top) and how it is to look (present.cpp's Look)
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec4 aPosUv;
layout(location = 1) in vec4 aSize;  // the picture's pixels, and how many of the display's each one takes
layout(location = 2) in vec4 aLook;  // the filter (0 whole pixels, 1 their edges smoothed, 2 smooth), the last picture's part, the grid
layout(location = 0) out vec2 vUv;
layout(location = 1) out vec4 vSize;
layout(location = 2) out vec4 vLook;
void main() {
    gl_Position = vec4(aPosUv.xy, 0.0, 1.0);
    vUv = aPosUv.zw;
    vSize = aSize;
    vLook = aLook;
}
