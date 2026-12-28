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
