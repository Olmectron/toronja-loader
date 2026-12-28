// What goes before and after a filter's text (port/filters) to make it a fragment shader for a DS screen: put together larger in uNow (alpha:
// how much of each point is the 3D), at the DS's own size in uSmall, and the picture before in uBefore. All three are read blended, held at
// their edges: in the middle of a pixel that is its own colour (cheaper on the console than texelFetch and its whole numbers)
#pragma once
static const char ds_filter_head[] = R"GLSL(#version 450
layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vSize;
layout(location = 2) in vec4 vLook;
layout(location = 0) out vec4 oColor;
layout(binding = 0) uniform sampler2D uNow;
layout(binding = 1) uniform sampler2D uSmall;
layout(binding = 2) uniform sampler2D uBefore;
#define PICTURE (vSize.xy)
#define SCALE (vSize.zw)
#define FRAME (vLook.w)
vec3 soft(vec2 p) { return textureLod(uNow, p / PICTURE, 0.0).rgb; }
vec3 softer(vec2 p) { return textureLod(uSmall, p / PICTURE, 0.0).rgb; }
vec3 pixel(vec2 p) { return textureLod(uSmall, (floor(p) + 0.5) / PICTURE, 0.0).rgb; }
vec3 before(vec2 p) { return textureLod(uBefore, (floor(p) + 0.5) / PICTURE, 0.0).rgb; }
vec3 sharp(vec2 p) {
    if (vLook.y > 1.5) return soft(p);
    vec2 cell = floor(p), d = p - cell - 0.5, flat_part = max(0.5 - 0.5 / SCALE, 0.0);
    return soft(cell + clamp((d - clamp(d, -flat_part, flat_part)) * SCALE, -0.5, 0.5) + 0.5);
}
float bright(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
)GLSL";
static const char ds_filter_tail[] = R"GLSL(
void main() { oColor = vec4(filter_at(vUv * PICTURE), vLook.x); }
)GLSL";
static const char ds_filter_tail_3d[] = R"GLSL(
void main() {
    vec2 p = vUv * PICTURE;
    vec4 own = textureLod(uNow, vUv, 0.0);
    vec3 c = own.a > 0.995 ? own.rgb : own.a < 0.005 ? filter_at(p) : mix(filter_at(p), own.rgb, own.a);
    oColor = vec4(c, vLook.x);
}
)GLSL";
