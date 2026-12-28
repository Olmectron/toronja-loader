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
// name: In the sun
// about: A portable's screen with no light of its own. The sun goes through its pixels, and they leave their shadow on the panel behind.
// The light crosses the pixels twice: coming in, at a slant (so what it brings is the shadow of the ones beside), and going out to the eye.
const vec2 FALLS = vec2(0.95, 1.25);                 // how far the shadow falls, in pixels: the sun is above, to the left
const float SHADOW = 0.60, OWN = 0.85, SLOW = 0.22;  // how dark it is, and the pixel itself; what remains of the last picture
const vec3 PANEL = vec3(0.93, 0.95, 0.84);
float grain(vec2 p) { return fract(sin(dot(p, vec2(12.9898, 78.233))) * 43758.5453); }
vec3 through(vec2 p) {  // what a pixel lets pass: never nothing; and all of it between one and the next
    vec3 c = mix(pixel(p), before(p), SLOW);
    vec2 d = abs(fract(p) - 0.5) * 2.0, blur = clamp(1.4 / SCALE, 0.04, 0.5);
    vec2 in_it = 1.0 - smoothstep(1.0 - blur * 1.6, vec2(1.0), d);
    c = 0.10 + 0.90 * c;
    return mix(vec3(1.0), c, mix(0.55, 1.0, in_it.x * in_it.y));
}
vec3 filter_at(vec2 p) {
    vec2 at = p / PICTURE;
    vec2 s = p - FALLS;
    vec3 light = through(s) * 2.0 + through(s + vec2(0.38, 0.12)) + through(s + vec2(-0.38, -0.12)) + through(s + vec2(0.12, -0.38)) + through(s + vec2(-0.12, 0.38));
    light /= 6.0;                                    // (soft: the panel is some way behind)
    vec3 c = PANEL * pow(light, vec3(SHADOW)) * pow(through(p), vec3(OWN));
    float shine = exp(-pow((at.x * 0.8 + at.y - 0.55) * 2.2, 2.0));  // the sky on the panel, in a slanting band
    c *= 0.93 + 0.13 * shine;
    c *= 0.985 + 0.03 * grain(floor(gl_FragCoord.xy * 0.5));
    c += vec3(0.05, 0.05, 0.045) * shine;            // and on the glass
    vec2 rim = smoothstep(vec2(0.0), 5.0 / PICTURE, at);  // the frame around it has a shadow too
    c *= 0.80 + 0.20 * min(rim.x, 1.0) * min(rim.y, 1.0);
    return clamp(c, 0.0, 1.0);
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
