#version 450
layout(binding = 0) uniform sampler2D uSrc;
layout(std140, binding = 3) uniform ZBlit { vec4 uScale; ivec4 uMode; };
void main() {
    vec4 t = texelFetch(uSrc, ivec2(gl_FragCoord.xy * uScale.xy + uScale.zw), 0);
    if (uMode.x != 0) {
        vec3 b = floor(t.gba * 255.0 + 0.5);
        gl_FragDepth = (b.x * 65536.0 + b.y * 256.0 + b.z) / 16777215.0;
    } else {
        gl_FragDepth = t.r;
    }
}
