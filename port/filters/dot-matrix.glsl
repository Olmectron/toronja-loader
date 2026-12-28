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
