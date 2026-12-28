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
// name: Dot matrix
// about: The first Game Boy's screen: each pixel a square dot apart from the next, with its shadow on the panel behind.
const float DOT = 0.86, SHADOW = 0.28;
const vec2 FALLS = vec2(0.22, 0.26);
float inside(vec2 p, float blur) {  // is this point of the pixel in its dot?
    vec2 d = abs(fract(p) - 0.5) * 2.0;
    vec2 e = 1.0 - smoothstep(vec2(DOT - blur), vec2(DOT + blur), d);
    return e.x * e.y;
}
vec3 filter_at(vec2 p) {
    float blur = clamp(1.0 / SCALE.x, 0.02, 0.4);
    vec3 panel = max(pixel(p), max(pixel(p + vec2(1.0, 0.0)), pixel(p + vec2(0.0, 1.0))));
    panel = mix(panel, vec3(bright(panel)), 0.25) * 0.94 + 0.05;
    vec2 s = p - FALLS;
    float shade = (1.0 - bright(pixel(s))) * inside(s, blur * 3.0) * SHADOW;
    vec3 behind = panel * (1.0 - shade), c = pixel(p);
    float solid = inside(p, blur) * mix(0.72, 1.0, 1.0 - bright(c));
    return mix(behind, c, solid);
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
