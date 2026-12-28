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
// name: Glow
// about: Bright things shine over what is around them, as lights at night.
const float SHINE = 0.55, FROM = 0.70;
vec3 lit(vec2 p) {
    vec3 c = softer(p);
    return c * c * smoothstep(FROM, 1.0, max(c.r, max(c.g, c.b)));
}
vec3 filter_at(vec2 p) {
    vec3 sum = lit(p) * 1.5;
    for (int i = 0; i < 4; i++) {
        float a = float(i) * 1.5708 + 0.3;
        sum += lit(p + vec2(cos(a), sin(a)) * 1.6) * 2.0;
    }
    for (int i = 0; i < 6; i++) {
        float a = float(i) * 1.0472 + 0.6;
        vec2 d = vec2(cos(a), sin(a));
        sum += lit(p + d * 3.4) * 0.8 + lit(p + d.yx * 6.0) * 0.4;
    }
    sum *= SHINE / 16.7 * 1.6;
    vec3 c = sharp(p);
    return 1.0 - (1.0 - c) * (1.0 - clamp(sum, 0.0, 1.0));
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
