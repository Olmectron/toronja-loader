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
