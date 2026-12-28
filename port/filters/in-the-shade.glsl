// name: In the shade
// about: A portable's screen with no light of its own, in the soft light of a room: its pixels leave their shadow on the panel, and nothing shines on it.
// The same screen as "In the sun", with light that comes from everywhere above and from nowhere in particular: the shadow is short and
// soft, white is the panel's own grey, and there is no reflection.
const vec2 FALLS = vec2(0.60, 0.80);                 // how far the shadow falls, in pixels
const float SHADOW = 0.62, SLOW = 0.18;              // how dark it is; what remains of the last picture
const vec3 PANEL = vec3(0.88, 0.89, 0.81);
vec3 filter_at(vec2 p) {
    vec2 at = p / PICTURE;
    vec3 c = mix(pixel(p), before(p), SLOW);
    c = mix(vec3(bright(c)), c, 0.88);               // (with little light behind them, colours are paler and black is a dark grey)
    c = 0.13 + 0.87 * c;
    vec2 d = abs(fract(p) - 0.5) * 2.0, blur = clamp(1.8 / SCALE, 0.05, 0.6);
    vec2 in_it = 1.0 - smoothstep(1.0 - blur, vec2(1.0), d);
    c = mix(vec3(1.0), c, 0.62 + 0.38 * in_it.x * in_it.y);  // between one pixel and the next the panel is seen
    vec3 shade = 0.12 + 0.44 * (softer(p - FALLS) + softer(p - FALLS * 2.1));
    c *= PANEL * mix(vec3(1.0), shade, SHADOW);
    vec2 rim = smoothstep(vec2(0.0), vec2(5.0, 9.0) / PICTURE, at);  // the frame around it stands higher: its shadow falls from the top and the left
    return c * (1.03 - 0.10 * at.y) * (0.72 + 0.28 * rim.x * rim.y);
}
