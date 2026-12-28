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
// name: Smooth edges
// about: Draws the steps of slanted lines as straight edges, as if the picture had more pixels.
// 3d: as it is
vec3 look(vec2 p) {  // the pixel's colour so that how different two look is the sum of their differences
    vec3 c = pixel(p);
    float y = bright(c);
    return vec3(y * 48.0, (c.b - y) * 7.0, (c.r - y) * 6.0);
}
float apart(vec3 a, vec3 b) { return dot(abs(a - b), vec3(1.0)); }
// How much of a corner of the pixel e is its neighbours' at the point q, from the pixel's centre towards the corner. f and h: the pixels
// beside e there, i the one between them; h5 and i5 those after h and i, f4 and i4 after f and i; cc and g the other two beside f and h.
// (hf, fb, ei, ec: how far apart h and f are, f and the one opposite h, e and i, e and cc)
float corner(vec3 e, vec3 f, vec3 h, vec3 i, vec3 d, vec3 cc, vec3 g, vec3 f4, vec3 h5, vec3 i4, vec3 i5, float hf, float fb, float ei, float ec, vec2 q, float blur) {
    float eg = apart(e, g), fg = apart(f, g), hc = apart(h, cc);
    float along = ec + eg + apart(i, h5) + apart(i, f4) + 4.0 * hf, across = apart(h, d) + apart(h, i5) + apart(f, i4) + fb + 4.0 * ei;
    float edge = q.x + q.y - 0.5;  // (the line that joins the middles of the two sides)
    if (fg * 2.0 <= hc && eg > 1.0) edge = max(edge, (q.x + 2.0 * q.y - 0.5) * 0.7);
    if (hc * 2.0 <= fg && ec > 1.0) edge = max(edge, (2.0 * q.x + q.y - 0.5) * 0.7);
    return along < across ? smoothstep(-blur, blur, edge) : 0.0;
}
vec3 filter_at(vec2 p) {
    vec2 c = floor(p) + 0.5, q = p - c;
    float blur = 0.7 / min(SCALE.x, SCALE.y);
    vec3 now = pixel(c);
    // Of the pixel's four sides, the point is nearest to one: only the two corners at its ends can reach it. x: towards that side, y: along it
    bool beside = abs(q.x) > abs(q.y);
    vec2 x = beside ? vec2(sign(q.x), 0.0) : vec2(0.0, sign(q.y)), y = beside ? vec2(0.0, 1.0) : vec2(1.0, 0.0);
    q = beside ? vec2(abs(q.x), q.y) : vec2(abs(q.y), q.x);
    if (max(q.x + abs(q.y) - 0.5, (2.0 * q.x + abs(q.y) - 0.5) * 0.7) <= -blur) return now;  // (too near the middle for any edge)
    vec3 e = look(c), f = look(c + x), d = look(c - x), up = look(c - y), down = look(c + y);
    float ef = apart(e, f), eu = apart(e, up), ed = apart(e, down);
    if (ef + eu + ed < 1.0) return now;  // (all of a colour)
    vec3 fu = look(c + x - y), fd = look(c + x + y), du = look(c - x - y), dd = look(c - x + y);
    vec3 f4 = look(c + 2.0 * x), fu4 = look(c + 2.0 * x - y), fd4 = look(c + 2.0 * x + y);
    vec3 up2 = look(c - 2.0 * y), down2 = look(c + 2.0 * y), fu2 = look(c + x - 2.0 * y), fd2 = look(c + x + 2.0 * y);
    float f_up = apart(f, up), f_down = apart(f, down), e_fu = apart(e, fu), e_fd = apart(e, fd), first = beside ? 0.0 : 0.0001;
    float a = corner(e, f, down, fd, d, fu, dd, f4, down2, fd4, fd2, f_down, f_up, e_fd, e_fu, q, blur);
    float b = corner(e, f, up, fu, d, fd, du, f4, up2, fu4, fu2, f_up, f_down, e_fu, e_fd, vec2(q.x, -q.y), blur);
    if (ef + ed >= 1.0 && a > 0.0) now = mix(now, pixel(ef + first <= ed ? c + x : c + y), a);
    if (ef + eu >= 1.0 && b > 0.0) now = mix(now, pixel(ef + first <= eu ? c + x : c - y), b);
    return now;
}

// (a screen shown at about its own size has no room for a filter's dots and lines: they would only change its colours)
void main() { FragColor = vec4(min(uA.z, uA.w) < 1.5 ? soft(vUv * PICTURE) : filter_at(vUv * PICTURE), 1.0); }
