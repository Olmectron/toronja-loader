// The corners of what the presenters draw of the DS's screens (shaders/screen_vsh.glsl), for present_dk.cpp and desktop/present_gl.cpp
#pragma once
#include "present_dk.h"

#include <algorithm>

namespace dsdk {
struct Vtx {
    float pos_uv[4], size[4], look[4], hi[4];
};
// a corner's part that says where the larger 3D (drawn to a3 past the screen) has this point of a screen shown to ar past its own
inline void put_hi(Vtx &t, const ds::Around &ar, const ds::Around &a3) {
    t.hi[0] = (t.pos_uv[2] * ar.w() - ar.x + a3.x) / a3.w(), t.hi[1] = (t.pos_uv[3] * ar.h() - ar.y + a3.y) / a3.h();
    t.hi[2] = t.hi[3] = 0;
}
// a screen's place in the picture (a strip: top left, top right, bottom left, bottom right). large: how many times larger than the DS's it
// was put together before (0: it wasn't, it's put together here, with the plain filter). hi: the larger 3D is in it
inline void quad_corners(const Quad &q, const ds::Around &ar, const ds::Around &a3, bool hi, int large, int plain, float lines, u32 number, Vtx out[4]) {
    const float up = lines / 720.0f, sx = (q.turn & 1 ? q.h : q.w) * up / ar.w(), sy = (q.turn & 1 ? q.w : q.h) * up / ar.h();
    for (int k = 0; k < 4; k++) {
        const float u = (float)(k & 1), v = (float)(k >> 1);
        float su, sv;
        switch (q.turn & 3) {  // (as main.cpp's Item::to_screen)
        case 1: su = v, sv = 1 - u; break;
        case 2: su = 1 - u, sv = 1 - v; break;
        case 3: su = 1 - v, sv = u; break;
        default: su = u, sv = v;
        }
        out[k] = {{(q.x + u * q.w) / 1280.0f * 2 - 1, 1 - (q.y + v * q.h) / 720.0f * 2, su, sv},
                  {(float)ar.w(), (float)ar.h(), sx, sy},
                  {std::clamp(q.opacity, 0, 100) / 100.0f, large ? (float)large : hi ? 1.0f : 0.0f, (float)plain, (float)(number & 0xffff)},
                  {}};
        put_hi(out[k], ar, a3);
    }
}
// is the 3D anywhere in a screen's pixels? (their alpha: gpu2d.cpp's mix_code)
inline bool has_3d(const u32 *px, const ds::Around &ar) {
    u32 all = ~0u;
    for (int i = 0, n = ar.w() * ar.h(); i < n; i++) all &= px[i];
    return all >> 24 != 0xff;
}
// a whole picture of a screen, to be filtered after (up: its first row is at the top)
inline void whole_corners(const ds::Around &ar, const ds::Around &a3, bool hi, bool up, Vtx out[4]) {
    for (int k = 0; k < 4; k++) {
        const float u = (float)(k & 1), v = (float)(k >> 1);
        out[k] = {{u * 2 - 1, up ? 1 - v * 2 : v * 2 - 1, u, v}, {(float)ar.w(), (float)ar.h(), 1, 1}, {1, hi ? 1.0f : 0.0f, 3, 0}, {}};
        put_hi(out[k], ar, a3);
    }
}
// A screen in the picture for another console, which is as a 3DS's (a receiver knows no other): each screen 320x240, the top one in the middle
// of 400x240. in: the part of the picture it may fill (what is drawn past the DS's own goes there too), in rows from the bottom up, as the
// picture is sent
struct Shared {
    int w, h;
    int x[2], y[2];  // (each screen's 320x240, from the top left)
    bool has[2];
};
inline Shared shared_places(int screen) {
    if (screen == 1) return {320, 240, {0, 0}, {0, 0}, {false, true}};
    return {400, screen == 2 ? 480 : 240, {40, 40}, {0, 240}, {true, screen == 2}};
}
inline void shared_corners(const Shared &to, int s, const ds::Around &ar, const ds::Around &a3, bool hi, float target_w, float target_h, Vtx out[4]) {
    const float left = to.x[s] - ar.x * 1.25f, top = to.y[s] - ar.y * 1.25f, w = ar.w() * 1.25f, h = ar.h() * 1.25f;
    for (int k = 0; k < 4; k++) {
        const float u = (float)(k & 1), v = (float)(k >> 1);
        out[k] = {{(left + u * w) / target_w * 2 - 1, 1 - (to.h - (top + v * h)) / target_h * 2, u, v}, {(float)ar.w(), (float)ar.h(), 1.25f, 1.25f}, {1, hi ? 1.0f : 0.0f, 0, 0}, {}};
        put_hi(out[k], ar, a3);
    }
}
}  // namespace dsdk
