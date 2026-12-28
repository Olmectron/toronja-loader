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
