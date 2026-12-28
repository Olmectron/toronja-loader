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
