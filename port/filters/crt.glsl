// name: CRT television
// about: A curved tube: its lines, thicker where it is brighter, its coloured stripes and a little glow.
const float CURVE = 0.035, STRIPES = 0.22, GLOW = 0.12;
vec3 row(vec2 p, float y) {  // a line of the picture at this column, a little soft across
    return (soft(vec2(p.x - 0.35, y)) + 2.0 * soft(vec2(p.x, y)) + soft(vec2(p.x + 0.35, y))) * 0.25;
}
vec3 filter_at(vec2 p) {
    vec2 at = p / PICTURE * 2.0 - 1.0;
    at *= 1.0 + CURVE * at.yx * at.yx;
    vec2 edge = smoothstep(vec2(1.0), vec2(0.985), abs(at));
    if (edge.x * edge.y <= 0.0) return vec3(0.0);
    p = (at * 0.5 + 0.5) * PICTURE;
    float y = floor(p.y) + 0.5, d = p.y - y;
    vec3 sum = vec3(0.0);
    for (int i = -1; i <= 1; i++) {
        vec3 c = row(p, y + float(i));
        c *= c;
        vec3 wide = mix(vec3(0.24), vec3(0.42), sqrt(c));  // (the beam)
        vec3 z = (d - float(i)) / wide;
        sum += c * exp(-z * z * 0.9) * 1.25;
    }
    vec3 around = soft(p + vec2(1.6, 0.6)) + soft(p + vec2(-1.6, -0.6)) + soft(p + vec2(0.6, -1.6)) + soft(p + vec2(-0.6, 1.6));
    sum += around * around * (GLOW / 16.0 * 4.0);
    float stripe = mod(floor(gl_FragCoord.x), 3.0);
    vec3 mask = vec3(stripe == 0.0, stripe == 1.0, stripe == 2.0);
    sum *= 1.0 - STRIPES + mask * STRIPES * 2.2;
    sum *= 1.0 - 0.18 * dot(at * at, at * at);
    return sqrt(clamp(sum, 0.0, 1.0)) * edge.x * edge.y;
}
