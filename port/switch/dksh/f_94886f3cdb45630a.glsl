#version 450
layout(binding = 0) uniform sampler2D uSrc;
layout(std140, binding = 3) uniform ZBlit { vec4 uScale; ivec4 uMode; };
void main() {
    uint s = uint(texelFetch(uSrc, ivec2(gl_FragCoord.xy * uScale.xy), 0).r * 255.0 + 0.5);
    if ((s & uint(uMode.y)) == 0u) discard;
}
