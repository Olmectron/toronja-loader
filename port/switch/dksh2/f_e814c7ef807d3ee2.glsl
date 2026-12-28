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
// name: Old TV cable
// about: A television by its antenna cable: the colours run into each other, and fine detail turns into colours that aren't there.
const float RAINBOW = 0.55, LINES = 0.18;
vec3 to_yiq(vec3 c) { return vec3(dot(c, vec3(0.299, 0.587, 0.114)), dot(c, vec3(0.596, -0.274, -0.322)), dot(c, vec3(0.211, -0.523, 0.312))); }
vec3 to_rgb(vec3 c) { return vec3(c.x + 0.956 * c.y + 0.621 * c.z, c.x - 0.272 * c.y - 0.647 * c.z, c.x - 1.106 * c.y + 1.703 * c.z); }
vec3 filter_at(vec2 p) {
    float y = floor(p.y) + 0.5, turn = 2.0944;       // (a third of the colour wave each pixel, and it moves with the line and the picture)
    float phase = mod(floor(p.y) + mod(FRAME, 2.0), 3.0) * turn;
    vec3 sum = vec3(0.0);
    float light = 0.0, all = 0.0, all_light = 0.0;
    for (int i = -5; i <= 5; i++) {
        float x = float(i) * 0.7;
        vec3 c = to_yiq(soft(vec2(p.x + x, y)));
        float w = exp(-x * x * 0.16), n = exp(-x * x * 1.6);
        float wave = (p.x + x) * turn + phase;
        light += c.x * n, all_light += n;
        sum.yz += (c.yz + (c.x * 2.0 * RAINBOW) * vec2(cos(wave), sin(wave))) * w, all += w;
    }
    vec3 c = vec3(light / all_light, sum.yz / all);
    vec3 rgb = to_rgb(c);
    float d = abs(fract(p.y) - 0.5) * 2.0;
    rgb *= 1.0 + LINES * 0.4 - LINES * d * d;
    return clamp(rgb, 0.0, 1.0);
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
