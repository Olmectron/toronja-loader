#version 450
layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 FragColor;
layout(binding = 0) uniform sampler2D uNow;
layout(binding = 1) uniform sampler2D uSmall;
layout(binding = 2) uniform sampler2D uBefore;
layout(std140, binding = 2) uniform Fsr { vec4 uA; ivec4 uQ; vec4 uR; vec4 uB; };
#define PICTURE (uA.xy)
#define SCALE (uA.zw)
#define FRAME (uR.y)
vec3 soft(vec2 p) { vec2 q = p / PICTURE; return textureLod(uNow, vec2(q.x, 1.0 - q.y), 0.0).rgb; }
vec3 softer(vec2 p) { vec2 q = p / PICTURE; return textureLod(uSmall, vec2(q.x, 1.0 - q.y), 0.0).rgb; }
vec3 pixel(vec2 p) { return softer(floor(p) + 0.5); }
vec3 before(vec2 p) { vec2 q = (floor(p) + 0.5) / PICTURE; return textureLod(uBefore, vec2(q.x, 1.0 - q.y), 0.0).rgb; }
vec3 sharp(vec2 p) {
    if (uR.x > 1.5) return soft(p);
    vec2 cell = floor(p), d = p - cell - 0.5, flat_part = max(0.5 - 0.5 / SCALE, 0.0);
    return soft(cell + clamp((d - clamp(d, -flat_part, flat_part)) * SCALE, -0.5, 0.5) + 0.5);
}
float bright(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
// name: Portable's LCD
// about: The screen of a portable console from near: red, green and blue in each pixel, and the gaps between them.
const float COLOUR = 0.32, GAP = 0.30;
vec3 filter_at(vec2 p) {
    vec3 c = sharp(p);
    c *= c;
    vec2 q = fract(p);
    float third = q.x * 3.0;
    vec3 off = abs(third - vec3(0.5, 1.5, 2.5));
    off = min(off, 3.0 - off);
    vec3 mask = 1.0 - COLOUR + COLOUR * 2.1 * (1.0 - smoothstep(0.35, 0.95, off));
    vec2 soft_edge = clamp(1.5 / SCALE, 0.05, 0.5), d = min(q, 1.0 - q);
    vec2 gap = 1.0 - GAP * vec2(0.55, 1.0) * (1.0 - smoothstep(vec2(0.0), soft_edge, d));
    c *= mask * gap.x * gap.y * 1.12;
    return sqrt(clamp(c, 0.0, 1.0));
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
