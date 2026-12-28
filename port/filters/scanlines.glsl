// name: Scanlines
// about: A flat screen with a dark line between each two of the picture's.
const float DARK = 0.45;
vec3 filter_at(vec2 p) {
    vec3 c = sharp(p);
    float d = abs(fract(p.y) - 0.5) * 2.0;
    float line = SCALE.y < 2.5 ? step(0.5, fract(p.y)) : smoothstep(0.35, 1.0, d);
    c *= 1.0 - DARK * line * (1.0 - 0.45 * bright(c));
    return min(c * 1.12, 1.0);
}
