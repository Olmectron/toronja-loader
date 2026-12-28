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
// name: Toy bricks
// about: The picture built with small bricks, each with its stud. Best with a large picture.
vec3 filter_at(vec2 p) {
    vec3 c = pixel(p);
    vec2 q = fract(p) - 0.5;
    float px = 1.0 / min(SCALE.x, SCALE.y), r = length(q), light = 1.0;
    vec2 d = 0.5 - abs(q);
    float edge = 1.0 - smoothstep(0.0, max(0.09, px), min(d.x, d.y));
    light -= edge * (q.x + q.y > 0.0 ? 0.30 : 0.02);                               // the side away from the light
    light -= 0.22 * smoothstep(0.42, 0.28, length(q - vec2(0.07, 0.09))) * smoothstep(0.30 - px, 0.30 + px, r);  // the stud's shadow
    float stud = 1.0 - smoothstep(0.30 - px, 0.30 + px, r);
    float rim = stud * smoothstep(0.20, 0.30, r);
    light += stud * 0.05 - rim * dot(q / max(r, 0.001), vec2(0.62, 0.78)) * 0.28;  // round at the top
    c = c * light + max(light - 1.0, 0.0) * 0.35;
    return clamp(c, 0.0, 1.0);
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
