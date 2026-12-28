#version 450
// The game's picture enlarged. Its pixels keep their shape: each is flat, and only where it meets the next is there one of the display's
// pixels between the two colours, so that a size that isn't a whole multiple has no pixels wider than others.
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 2) in vec4 vLook;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uNow;
layout(binding = 1) uniform sampler2D uBefore;
void main() {
    vec2 t = vUv * vSize.xy;
    vec2 cell = floor(t), in_cell = t - cell, p = t;
    if (vLook.x < 0.5) {
        p = cell + 0.5;
    } else if (vLook.x < 1.5) {
        vec2 flat_part = max(0.5 - 0.5 / vSize.zw, 0.0);
        vec2 d = in_cell - 0.5;
        p = cell + clamp((d - clamp(d, -flat_part, flat_part)) * vSize.zw, -0.5, 0.5) + 0.5;
    }
    vec2 uv = clamp(p, vec2(0.5), vSize.xy - 0.5) / vec2(640.0, 360.0);  // (the picture is the corner of a texture of that size)
    vec3 c = texture(uNow, uv).rgb;
    if (vLook.y > 0.0) c = mix(c, texture(uBefore, uv).rgb, vLook.y);  // (a slow screen: what flickers every other picture is seen through)
    if (vLook.z > 0.0) {  // the lines between a screen's pixels
        vec2 d = abs(in_cell - 0.5) * 2.0;
        vec2 edge = smoothstep(vec2(1.0) - 2.0 / vSize.zw, vec2(1.0), d);
        c *= 1.0 - vLook.z * max(edge.x, edge.y);
    }
    oColor = vec4(c, 1.0);
}
