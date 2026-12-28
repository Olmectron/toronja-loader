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
// name: Painting
// about: Flat strokes of the colours around each point, as with a brush.
const float BRUSH = 0.60;
// how even a corner of the surroundings is (w: the less, the more even), and its colour
vec4 corner(vec2 p, vec2 to) {
    vec3 sum = vec3(0.0), squares = vec3(0.0);
    for (int y = 0; y < 3; y++)
        for (int x = 0; x < 3; x++) {
            vec3 c = soft(p + to * vec2(float(x), float(y)) * BRUSH);
            sum += c, squares += c * c;
        }
    sum /= 9.0;
    vec3 v = squares / 9.0 - sum * sum;
    return vec4(sum, v.r + v.g + v.b);
}
vec3 filter_at(vec2 p) {
    vec4 a = corner(p, vec2(1.0, 1.0)), b = corner(p, vec2(-1.0, 1.0)), c = corner(p, vec2(1.0, -1.0)), d = corner(p, vec2(-1.0, -1.0));
    // (the even ones count for nearly everything)
    vec4 w = 1.0 / (pow(vec4(a.w, b.w, c.w, d.w), vec4(2.0)) * 40000.0 + 0.02);
    vec3 paint = (a.rgb * w.x + b.rgb * w.y + c.rgb * w.z + d.rgb * w.w) / dot(w, vec4(1.0));
    float cloth = sin(p.x * 6.2832) * sin(p.y * 6.2832);
    return clamp(paint * (1.0 + 0.025 * cloth), 0.0, 1.0);
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
