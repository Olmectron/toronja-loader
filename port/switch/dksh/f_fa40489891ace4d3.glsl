#version 450
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uSrc;
layout(std140, binding = 2) uniform Alias { ivec4 uA; ivec4 uB; };
void main() {
    ivec2 f = ivec2(gl_FragCoord.xy);
    ivec2 px = f / uA.w, sub = f - px * uA.w;
    int ym = uB.y - 1 - px.y;  // the pixel's row in memory (the texture's rows go up)
    int tile = (ym >> 3) * uB.x + (px.x >> 3) + uB.z;
    if (tile < 0 || tile >= uA.z) discard;
    int ty = tile / uA.x, tx = tile - ty * uA.x;
    ivec2 sp = ivec2(tx * 8 + (px.x & 7), uA.y - 1 - (ty * 8 + (ym & 7)));
    FragColor = texelFetch(uSrc, sp * uA.w + sub, 0);
}
