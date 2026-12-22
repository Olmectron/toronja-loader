#version 450
// a DS 3D polygon's corner (present_dk.cpp), placed by the DS's own geometry engine: its clip position, its colour and alpha
// (0-31, as the DS has them), its texture coordinates (in the texture's size) and how it's drawn (the polygon's mode, textured)
out gl_PerVertex { vec4 gl_Position; };
layout(location = 0) in vec4 aPos;
layout(location = 1) in vec4 aColor;
layout(location = 2) in vec4 aUvMode;
layout(location = 0) out vec4 vColor;
layout(location = 1) out vec2 vUv;
layout(location = 2) flat out vec2 vMode;
void main() {
    gl_Position = aPos;
    vColor = aColor;
    vUv = aUvMode.xy;
    vMode = aUvMode.zw;
}
