// The "60 fps" option's arithmetic (gl_backend.cpp's fps60 section): a vertex program's float uniforms halfway between two frames.
// Only rows that hold a rigid transform in both frames are blended: three rows of four, the 3x3 part a rotation times a scale (per
// axis, on either side) and the fourth column a translation, as the PICA's dp4 rows hold a model or bone matrix. The rotation goes
// along the shorter arc (quaternions), scale and translation in a straight line. Anything else (colours, light vectors, projection
// rows that don't change, shears) keeps the newer frame's value. No dependencies: tools/switch/fps60_test.cpp checks it on the PC.
#pragma once
#include <cmath>
#include <cstring>

namespace fps60 {

struct Rigid {
    float q[4];  // x y z w, unit
    float s[3];  // the scale of each column (cols) or row (rows)
    float t[3];
};

// m: three rows of four. cols: m's 3x3 = rotation * diag(s) (each column a scaled axis); else diag(s) * rotation (each row).
inline bool decompose(const float m[3][4], bool cols, Rigid &out) {
    float r[3][3];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            const float v = m[i][j];
            if (!std::isfinite(v)) return false;
            r[i][j] = v;
        }
    for (int i = 0; i < 3; i++) {
        if (!std::isfinite(m[i][3])) return false;
        out.t[i] = m[i][3];
    }
    for (int k = 0; k < 3; k++) {
        float n = 0;
        for (int e = 0; e < 3; e++) n += cols ? r[e][k] * r[e][k] : r[k][e] * r[k][e];
        n = std::sqrt(n);
        if (!(n > 1e-6f) || !(n < 1e6f)) return false;
        out.s[k] = n;
        for (int e = 0; e < 3; e++) (cols ? r[e][k] : r[k][e]) /= n;
    }
    // orthonormal: the normalised axes at right angles to each other, and no mirror
    auto dot = [&](int a, int b) {
        float d = 0;
        for (int e = 0; e < 3; e++) d += cols ? r[e][a] * r[e][b] : r[a][e] * r[b][e];
        return d;
    };
    if (std::fabs(dot(0, 1)) > 2e-3f || std::fabs(dot(0, 2)) > 2e-3f || std::fabs(dot(1, 2)) > 2e-3f) return false;
    const float det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                      r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (!(det > 0.99f && det < 1.01f)) return false;
    // the rotation as a quaternion (the largest of the four computed first, for precision)
    float *q = out.q;
    const float tr = r[0][0] + r[1][1] + r[2][2];
    if (tr > 0) {
        const float s = std::sqrt(tr + 1.0f) * 2;
        q[3] = 0.25f * s, q[0] = (r[2][1] - r[1][2]) / s, q[1] = (r[0][2] - r[2][0]) / s, q[2] = (r[1][0] - r[0][1]) / s;
    } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
        const float s = std::sqrt(1.0f + r[0][0] - r[1][1] - r[2][2]) * 2;
        q[3] = (r[2][1] - r[1][2]) / s, q[0] = 0.25f * s, q[1] = (r[0][1] + r[1][0]) / s, q[2] = (r[0][2] + r[2][0]) / s;
    } else if (r[1][1] > r[2][2]) {
        const float s = std::sqrt(1.0f + r[1][1] - r[0][0] - r[2][2]) * 2;
        q[3] = (r[0][2] - r[2][0]) / s, q[0] = (r[0][1] + r[1][0]) / s, q[1] = 0.25f * s, q[2] = (r[1][2] + r[2][1]) / s;
    } else {
        const float s = std::sqrt(1.0f + r[2][2] - r[0][0] - r[1][1]) * 2;
        q[3] = (r[1][0] - r[0][1]) / s, q[0] = (r[0][2] + r[2][0]) / s, q[1] = (r[1][2] + r[2][1]) / s, q[2] = 0.25f * s;
    }
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (!(n > 0.5f)) return false;
    for (int i = 0; i < 4; i++) q[i] /= n;
    return true;
}

inline void compose(const Rigid &x, bool cols, float m[3][4]) {
    const float X = x.q[0], Y = x.q[1], Z = x.q[2], W = x.q[3];
    const float r[3][3] = {{1 - 2 * (Y * Y + Z * Z), 2 * (X * Y - Z * W), 2 * (X * Z + Y * W)},
                           {2 * (X * Y + Z * W), 1 - 2 * (X * X + Z * Z), 2 * (Y * Z - X * W)},
                           {2 * (X * Z - Y * W), 2 * (Y * Z + X * W), 1 - 2 * (X * X + Y * Y)}};
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) m[i][j] = r[i][j] * (cols ? x.s[j] : x.s[i]);
        m[i][3] = x.t[i];
    }
}

// Halfway (t of the way) from a (the older frame) to b. False: not a rigid transform in both, or too far apart to be one motion
// (a camera cut, an object put elsewhere: *cut set): out untouched, b is kept.
inline bool blend_rows(const float a[3][4], const float b[3][4], float t, float out[3][4], bool *cut = nullptr) {
    // only the translation moved: that alone, the rest exactly b's
    bool same3 = true;
    for (int i = 0; i < 3 && same3; i++) same3 = !memcmp(a[i], b[i], 3 * sizeof(float));
    Rigid ra, rb;
    bool cols = true;
    if (!decompose(a, true, ra) || !decompose(b, true, rb)) {
        cols = false;
        if (!decompose(a, false, ra) || !decompose(b, false, rb)) return false;
    }
    if (same3) {
        for (int i = 0; i < 3; i++) {
            memcpy(out[i], b[i], 3 * sizeof(float));
            out[i][3] = a[i][3] + (b[i][3] - a[i][3]) * t;
        }
        return true;
    }
    for (int k = 0; k < 3; k++) {
        const float ratio = rb.s[k] / ra.s[k];
        if (!(ratio > 0.5f && ratio < 2.0f)) return false;  // (a pop from or to nothing, as a hidden part shown)
    }
    float d = ra.q[0] * rb.q[0] + ra.q[1] * rb.q[1] + ra.q[2] * rb.q[2] + ra.q[3] * rb.q[3];
    float qb[4] = {rb.q[0], rb.q[1], rb.q[2], rb.q[3]};
    if (d < 0) {  // the shorter way round
        d = -d;
        for (float &v : qb) v = -v;
    }
    if (d > 1) d = 1;
    if (d < 0.8660254f) {  // more than 60 degrees in a frame: a cut, not a motion
        if (cut) *cut = true;
        return false;
    }
    Rigid m;
    const float th = std::acos(d);
    if (th < 1e-4f) {
        for (int i = 0; i < 4; i++) m.q[i] = ra.q[i] + (qb[i] - ra.q[i]) * t;
    } else {
        const float s0 = std::sin((1 - t) * th) / std::sin(th), s1 = std::sin(t * th) / std::sin(th);
        for (int i = 0; i < 4; i++) m.q[i] = ra.q[i] * s0 + qb[i] * s1;
    }
    const float n = std::sqrt(m.q[0] * m.q[0] + m.q[1] * m.q[1] + m.q[2] * m.q[2] + m.q[3] * m.q[3]);
    for (float &v : m.q) v /= n;
    for (int k = 0; k < 3; k++) m.s[k] = ra.s[k] + (rb.s[k] - ra.s[k]) * t;
    for (int k = 0; k < 3; k++) m.t[k] = ra.t[k] + (rb.t[k] - ra.t[k]) * t;
    compose(m, cols, out);
    return true;
}

// A draw's 96 float uniforms halfway between the older frame's (a) and the newer's (b), into out (b's copy to start with). Each row
// that changed is tried as the first, second, then third row of a matrix (rows aligned as the game laid them out). Returns the
// matrices blended; *cuts, when asked for, is how many were too far apart.
inline unsigned blend_uniforms(const float a[96][4], const float b[96][4], float t, float out[96][4], unsigned *cuts = nullptr) {
    memcpy(out, b, 96 * 4 * sizeof(float));
    bool done[96] = {};
    unsigned n = 0;
    for (int r = 0; r < 96; r++) {
        if (done[r] || !memcmp(a[r], b[r], 4 * sizeof(float))) continue;
        for (int back = 0; back < 3; back++) {
            const int s = r - back;
            if (s < 0 || s + 3 > 96 || done[s] || done[s + 1] || done[s + 2]) continue;
            float m[3][4];
            bool cut = false;
            if (!blend_rows(a + s, b + s, t, m, &cut)) {
                if (cut && cuts) ++*cuts;
                continue;
            }
            memcpy(out + s, m, sizeof m);
            done[s] = done[s + 1] = done[s + 2] = true;
            n++;
            break;
        }
    }
    return n;
}

}  // namespace fps60
