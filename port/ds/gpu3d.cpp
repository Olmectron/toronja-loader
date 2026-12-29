// The 3D engine: the geometry engine's commands (matrices, lighting, vertices and polygons, clipped to the view and laid out on the
// screen) and the rendering engine, in software here: depth, textures in all seven formats, vertex colours, toon and highlight,
// alpha test and blending. The picture is made at VBlank after the game's SWAP_BUFFERS and shown as engine A's BG0.
#include "ds.h"
#include "beyond3d.h"
#include "nap.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <math.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

namespace ds {

namespace {

typedef s32 Mtx[16];  // 20.12, row-major; a vertex is a row: v' = v * M

struct Vertex {
    float sx, sy, sz, sw;  // on the screen (sw 0: not worked out yet)
    float r, g, b;         // 0-31
    float s, t;            // texels
    float x, y, z, w;      // clip space
    u32 out;               // the edges it is beyond: bits 0-2 right, top, far; 3-5 left, bottom, near
};

struct Poly {
    int nv;
    u32 attr, tex, pltt;
    bool translucent, flat;
    float v[10][9];  // each corner: a Vertex's first nine, as Poly3D's
    Poly() {}        // (nothing cleared: a scene makes thousands, and add_polygon fills them)
};

typedef float vf4 __attribute__((vector_size(16)));
typedef s32 vi4 __attribute__((vector_size(16)));
static inline vf4 vf(float a) { return vf4{a, a, a, a}; }
static inline vf4 load4(const float *q) {
    vf4 v;
    memcpy(&v, q, 16);
    return v;
}
#if defined(__aarch64__)
static inline vf4 vmax0(vf4 a) { return (vf4)vmaxq_f32((float32x4_t)a, vdupq_n_f32(0)); }
static inline vf4 vleast(vf4 a, vf4 b) { return (vf4)vminq_f32((float32x4_t)a, (float32x4_t)b); }
#else
static inline vf4 vmax0(vf4 a) { return a < vf(0) ? vf(0) : a; }
static inline vf4 vleast(vf4 a, vf4 b) { return b < a ? b : a; }
#endif

struct G3 {
    Mtx proj, pos, vec, tex;
    Mtx proj_stack[1], pos_stack[32], vec_stack[32], tex_stack[1];
    int pos_sp = 0, proj_sp = 0, tex_sp = 0;
    bool stack_error = false;
    Mtx clip;
    bool clip_dirty = false;  // (the clip matrix is made again when it's next needed: games change their matrices many times between vertices)
    int mode = 0;
    // the command being collected
    u32 cmds = 0;   // packed: up to four commands still to come
    int ncmds = 0;
    u32 cur = 0;
    u32 params[32];
    int nparams = 0;
    // vertex state
    s16 vx = 0, vy = 0, vz = 0;
    u16 color = 0x7fff;
    float cr = 31, cg = 31, cb = 31;
    s16 ts = 0, tt = 0;
    float out_s = 0, out_t = 0;
    u32 polyattr = 0, polyattr_cur = 0, teximage = 0, pltt = 0;
    int prim = 0;
    Vertex strip[4];
    u8 order[4] = {0, 1, 2, 3};  // (the strip's corners by turn: the ones that stay for the next polygon aren't moved)
    int nstrip = 0, strip_count = 0;
    // lighting
    u16 diffuse = 0, ambient = 0, specular = 0, emission = 0;
    bool use_shine = false;
    u8 shine[128];
    s32 light_dir[4][3];
    u16 light_col[4];
    // (the same as floats, made when they change: a normal comes for each vertex. The four lights side by side: they are worked out at once)
    vf4 lx = {}, ly = {}, lz = {}, hx = {}, hy = {}, hz = {};
    vf4 lit[4] = {};  // each light's red, green, blue (0-1)
    vf4 mat[3] = {};  // specular, diffuse, ambient; red, green, blue (0-31)
    vf4 em = {};      // emission
    s32 normal[3];
    // viewport
    int vx1 = 0, vy1 = 0, vx2 = 255, vy2 = 191;
    Around around;      // how far past the screen the scene being made goes
    Around around_was;  // and the finished one
    bool flat_too;      // what is flat goes past the screen's edges too: the last picture was a flat place (beyond3d.h)
    int beyond = 0;     // its polygons that are wholly out of the screen: the game isn't told of them
    int beyond_was = 0; // and the finished one's
    // tests
    bool box_result = false;
    s32 pos_result[4] = {};
    s16 vec_result[3] = {};
    // polygon lists: being made, and the one swapped in for the next picture
    std::vector<Poly> polys, render_polys;
    bool swap_pending = false;
    bool late = false;  // (this vblank's polygons wait for line 214, gpu3d_late)
    u32 swap_param = 0, render_swap = 0;
    u32 vertex_count = 0;
    // the rendering engine's registers
    u16 clear_color = 0, clear_alpha = 0, clear_depth = 0x7fff;
    u8 alpha_ref = 0;
    u16 toon[32];
    u16 edge[8];
    u16 fog_color = 0, fog_offset = 0;
    u8 fog_table[32];
    // the picture
    u32 fb[256 * 192];
    float depth[256 * 192];
    u8 attr_id[256 * 192];
    bool have_picture = false;
};
static G3 g;

static const int NPARAMS[256] = {
    // 0x00-0x0f
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x10-0x1f
    1, 0, 1, 1, 1, 0, 16, 12, 16, 12, 9, 3, 3, 0, 0, 0,
    // 0x20-0x2f
    1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0,
    // 0x30-0x3f
    1, 1, 1, 1, 32, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x40-0x4f
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x50
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x60
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    // 0x70
    3, 2, 1,
};

static void identity(Mtx m) {
    memset(m, 0, sizeof(Mtx));
    m[0] = m[5] = m[10] = m[15] = 0x1000;
}

// row * M, in 64 bits: a row of a matrix, or a point (w then 1.0)
#if defined(__aarch64__)
struct Row64 { int64x2_t lo, hi; };
static inline Row64 row_times(s32 x, s32 y, s32 z, const Mtx &m) {
    const int32x4_t a = vld1q_s32(m), b = vld1q_s32(m + 4), c = vld1q_s32(m + 8);
    int64x2_t lo = vmull_n_s32(vget_low_s32(a), x), hi = vmull_high_n_s32(a, x);
    lo = vmlal_n_s32(lo, vget_low_s32(b), y), hi = vmlal_high_n_s32(hi, b, y);
    lo = vmlal_n_s32(lo, vget_low_s32(c), z), hi = vmlal_high_n_s32(hi, c, z);
    return {lo, hi};
}
#endif
static void mul(Mtx out, const Mtx &a, const Mtx &b) {  // out = a * b
#if defined(__aarch64__)
    const int32x4_t last = vld1q_s32(b + 12);
    int32x4_t r[4];
    for (int i = 0; i < 4; i++) {
        Row64 q = row_times(a[i * 4], a[i * 4 + 1], a[i * 4 + 2], b);
        q.lo = vmlal_n_s32(q.lo, vget_low_s32(last), a[i * 4 + 3]), q.hi = vmlal_high_n_s32(q.hi, last, a[i * 4 + 3]);
        r[i] = vshrn_high_n_s64(vshrn_n_s64(q.lo, 12), q.hi, 12);
    }
    for (int i = 0; i < 4; i++) vst1q_s32(out + i * 4, r[i]);
#else
    Mtx r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            s64 s = 0;
            for (int k = 0; k < 4; k++) s += (s64)a[i * 4 + k] * b[k * 4 + j];
            r[i * 4 + j] = (s32)(s >> 12);
        }
    memcpy(out, r, sizeof r);
#endif
}
// a point through the clip matrix
static inline vf4 through(s32 x, s32 y, s32 z, const Mtx &m) {
#if defined(__aarch64__)
    Row64 q = row_times(x, y, z, m);
    const int32x4_t last = vld1q_s32(m + 12);
    q.lo = vaddq_s64(q.lo, vshll_n_s32(vget_low_s32(last), 12)), q.hi = vaddq_s64(q.hi, vshll_high_n_s32(last, 12));
    const float64x2_t lo = vcvtq_f64_s64(vshrq_n_s64(q.lo, 12)), hi = vcvtq_f64_s64(vshrq_n_s64(q.hi, 12));
    return (vf4)vmulq_n_f32(vcvt_high_f32_f64(vcvt_f32_f64(lo), hi), 1 / 4096.f);
#else
    vf4 v;
    for (int j = 0; j < 4; j++) v[j] = (float)(((s64)x * m[j] + (s64)y * m[4 + j] + (s64)z * m[8 + j] + 0x1000ll * m[12 + j]) >> 12) / 4096.f;
    return v;
#endif
}
// a normal through the vector matrix
static inline vf4 turned(const s32 *n, const Mtx &m) {
#if defined(__aarch64__)
    const Row64 q = row_times(n[0], n[1], n[2], m);
    return (vf4)vcvtq_n_f32_s32(vshrn_high_n_s64(vshrn_n_s64(q.lo, 12), q.hi, 12), 12);
#else
    vf4 v{};
    for (int j = 0; j < 3; j++) v[j] = (float)(s32)(((s64)n[0] * m[j] + (s64)n[1] * m[4 + j] + (s64)n[2] * m[8 + j]) >> 12) / 4096.f;
    return v;
#endif
}

static void update_clip() { g.clip_dirty = true; }
static const Mtx &clipm() {
    if (g.clip_dirty) mul(g.clip, g.pos, g.proj), g.clip_dirty = false;
    return g.clip;
}

static Mtx &current() {
    switch (g.mode) {
    case 0: return g.proj;
    case 3: return g.tex;
    default: return g.pos;
    }
}

// M = N * M, for the matrices the mode names
static void mult(const Mtx &n) {
    if (g.mode == 2) {
        mul(g.pos, n, g.pos);
        mul(g.vec, n, g.vec);
    } else {
        Mtx &m = current();
        mul(m, n, m);
    }
    if (g.mode != 3) update_clip();
}

static void load(const Mtx n) {
    if (g.mode == 2) {
        memcpy(g.pos, n, sizeof(Mtx));
        memcpy(g.vec, n, sizeof(Mtx));
    } else {
        memcpy(current(), n, sizeof(Mtx));
    }
    if (g.mode != 3) update_clip();
}

static inline float c6(u32 c5) { return (float)c5; }

static void set_color(u16 c) {
    g.color = c;
    g.cr = (float)(c & 31), g.cg = (float)((c >> 5) & 31), g.cb = (float)((c >> 10) & 31);
}

static void light_floats(int i) {
    const s32 *L = g.light_dir[i];
    const float x = L[0] / 4096.f, y = L[1] / 4096.f, z = L[2] / 4096.f;
    g.lx[i] = x, g.ly[i] = y, g.lz[i] = z;
    // half vector of the light and the line of sight (0, 0, -1)
    g.hx[i] = x / 2, g.hy[i] = y / 2, g.hz[i] = (z - 1) / 2;
    const u16 lc = g.light_col[i];
    g.lit[i] = vf4{(float)(lc & 31), (float)((lc >> 5) & 31), (float)((lc >> 10) & 31), 0} / vf(31);
}
static vf4 rgb31(u16 c) { return vf4{(float)(c & 31), (float)((c >> 5) & 31), (float)((c >> 10) & 31), 0}; }
static void material_floats() {
    g.mat[0] = rgb31(g.specular), g.mat[1] = rgb31(g.diffuse), g.mat[2] = rgb31(g.ambient);
    g.em = rgb31(g.emission);
}

static void lighting() {
    // the vertex colour from the material and the lights on (POLYGON_ATTR bits 0-3), with the normal as the vector matrix turned it
    const vf4 n = turned(g.normal, g.vec);
    const vf4 nx = vf(n[0]), ny = vf(n[1]), nz = vf(n[2]);
    const vf4 dif = vmax0(-(g.lx * nx + g.ly * ny + g.lz * nz));
    vf4 sh = vmax0(-(g.hx * nx + g.hy * ny + g.hz * nz));
    sh = vleast(sh * sh, vf(1));
    vf4 c = g.em;
    for (u32 on = g.polyattr_cur & 15, i = 0; on; on >>= 1, i++) {
        if (!(on & 1)) continue;
        float s = sh[i];
        if (g.use_shine) s = g.shine[std::min(127, (int)(s * 127))] / 255.f;
        c += (g.mat[0] * vf(s) + g.mat[1] * vf(dif[i]) + g.mat[2]) * g.lit[i];
    }
    c = vleast(c, vf(31));
    g.cr = c[0], g.cg = c[1], g.cb = c[2];
}

static void texcoord_from(int src) {
    // texture coordinates through the texture matrix: 1 the coordinates, 2 the normal, 3 the vertex
    const Mtx &m = g.tex;
    if (src == 1) {
        const s64 s = (s64)g.ts, t = (s64)g.tt;
        g.out_s = (float)((s * m[0] + t * m[4] + m[8] + m[12]) >> 12) / 16.f;
        g.out_t = (float)((s * m[1] + t * m[5] + m[9] + m[13]) >> 12) / 16.f;
    } else if (src == 2) {
        const s64 nx = g.normal[0], ny = g.normal[1], nz = g.normal[2];
        g.out_s = (float)(((nx * m[0] + ny * m[4] + nz * m[8]) >> 21) + g.ts) / 16.f;
        g.out_t = (float)(((nx * m[1] + ny * m[5] + nz * m[9]) >> 21) + g.tt) / 16.f;
    } else if (src == 3) {
        const s64 x = g.vx, y = g.vy, z = g.vz;
        g.out_s = (float)(((x * m[0] + y * m[4] + z * m[8]) >> 24) + g.ts) / 16.f;
        g.out_t = (float)(((x * m[1] + y * m[5] + z * m[9]) >> 24) + g.tt) / 16.f;
    } else {
        g.out_s = g.ts / 16.f, g.out_t = g.tt / 16.f;
    }
}

// ---------------------------------------------------------------- polygons
// (fixed arrays: a polygon of 4 corners cut by 6 planes has at most 10; nothing allocated for each polygon)
enum { MAXV = 16 };
static int clip_against(const Vertex *in, int n, Vertex *out, int axis, float sign, float far) {
    // keep sign*coord <= w * far
    int m = 0;
    for (int i = 0; i < n; i++) {
        const Vertex &a = in[i], &b = in[i + 1 == n ? 0 : i + 1];
        const float ca = (axis == 0 ? a.x : axis == 1 ? a.y : a.z) * sign, cb = (axis == 0 ? b.x : axis == 1 ? b.y : b.z) * sign;
        const float aw = a.w * far, bw = b.w * far;
        const bool ina = ca <= aw, inb = cb <= bw;
        if (ina && m < MAXV) out[m++] = a;
        if (ina != inb && m < MAXV) {
            const float t = (aw - ca) / ((aw - ca) - (bw - cb));
            Vertex &v = out[m++];
            v.x = a.x + (b.x - a.x) * t, v.y = a.y + (b.y - a.y) * t, v.z = a.z + (b.z - a.z) * t, v.w = a.w + (b.w - a.w) * t;
            v.r = a.r + (b.r - a.r) * t, v.g = a.g + (b.g - a.g) * t, v.b = a.b + (b.b - a.b) * t;
            v.s = a.s + (b.s - a.s) * t, v.t = a.t + (b.t - a.t) * t;
        }
    }
    return m;
}

// how much further than the screen's edge, across (0) or down (1), what is drawn now is kept: a scene in perspective that fills the screen,
// as far as is asked; the rest (what a game places on the screen itself, a part of it with a view of its own) as the DS does
static bool in_perspective() { return g.proj[3] | g.proj[7] | g.proj[11]; }
static float reach(int axis) {
    if (axis == 0) return g.around.x && !g.vx1 && g.vx2 == 255 && (g.flat_too || in_perspective()) ? 1 + g.around.x / 128.f : 1.f;
    if (axis == 1) return g.around.y && !g.vy1 && g.vy2 == 191 && (g.flat_too || in_perspective()) ? 1 + g.around.y / 96.f : 1.f;
    return 1.f;
}

static inline u32 beyond(vf4 p, vf4 far) {  // Vertex::out
    const vf4 w = vf(p[3]) * far;
    const vi4 a = (p > w) & vi4{1, 2, 4, 0}, b = (-p > w) & vi4{8, 16, 32, 0};
#if defined(__aarch64__)
    return (u32)vaddvq_s32((int32x4_t)(a | b));
#else
    const vi4 c = a | b;
    return (u32)(c[0] | c[1] | c[2]);
#endif
}
static inline void on_screen(Vertex &q) {
    const float w = q.w != 0 ? q.w : 0.0001f;
    const vf4 d = load4(&q.x) / vf(w);
    q.sx = (d[0] + 1) * (float)(g.vx2 - g.vx1 + 1) / 2 + g.vx1;
    q.sy = 192 - ((d[1] + 1) * (float)(g.vy2 - g.vy1 + 1) / 2 + g.vy1);
    q.sz = d[2];
    q.sw = w;
}
static void add_polygon(Vertex *const *corners, int n) {
    if ((int)g.polys.size() - g.beyond >= 2048 || g.polys.size() >= (size_t)k_polys) return;
    const bool wide = g.around.x | g.around.y;
    float far[3] = {1.f, 1.f, 1.f};
    if (__builtin_expect(wide, 0)) {
        far[0] = reach(0), far[1] = reach(1);
        for (int i = 0; i < n; i++) corners[i]->out = beyond(load4(&corners[i]->x), vf4{far[0], far[1], 1, 1});
    }
    u32 any = 0, all = 63;
    for (int i = 0; i < n; i++) any |= corners[i]->out, all &= corners[i]->out;
    if (all) return;  // (wholly beyond an edge)
    Vertex buf[2][MAXV];
    Vertex *cut[MAXV];
    int nv = n;
    if (any) {
        for (int i = 0; i < n; i++) buf[1][i] = *corners[i];
        const Vertex *v = buf[1];
        int cur = 0;
        for (int axis = 0; axis < 3 && nv; axis++)
            for (int s = 0; s < 2 && nv; s++) {
                if (!(any >> (axis + 3 * s) & 1)) continue;  // (all inside this edge, and what the others cut off doesn't change that)
                nv = clip_against(v, nv, buf[cur], axis, s ? -1.f : 1.f, far[axis]);
                v = buf[cur];
                cur ^= 1;
            }
        if (nv < 3 || nv > 10) return;
        for (int i = 0; i < nv; i++) cut[i] = const_cast<Vertex *>(&v[i]), cut[i]->sw = 0;
        corners = cut;
    }
    for (int i = 0; i < nv; i++)
        if (corners[i]->sw == 0) on_screen(*corners[i]);
    // facing, from the winding on screen (y down): counter-clockwise as seen is the front
    float area = 0;
    for (int i = 0; i < nv; i++) {
        const Vertex &a = *corners[i], &b = *corners[i + 1 == nv ? 0 : i + 1];
        area += a.sx * b.sy - b.sx * a.sy;
    }
    const u32 attr = g.polyattr_cur;
    if (area < 0 ? !(attr & 0x80) : !(attr & 0x40)) return;
    g.polys.emplace_back();
    Poly &p = g.polys.back();
    p.nv = nv;
    p.attr = attr;
    p.tex = g.teximage;
    p.pltt = g.pltt;
    const int alpha = (attr >> 16) & 31;
    const int fmt = (g.teximage >> 26) & 7;
    p.translucent = (alpha > 0 && alpha < 31) || fmt == 1 || fmt == 6;
    p.flat = !in_perspective();
    for (int i = 0; i < nv; i++) memcpy(p.v[i], &corners[i]->sx, sizeof p.v[i]);
    if (__builtin_expect(far[0] > 1 || far[1] > 1, 0)) {
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (int i = 0; i < nv; i++) {
            x0 = std::min(x0, p.v[i][0]), x1 = std::max(x1, p.v[i][0]);
            y0 = std::min(y0, p.v[i][1]), y1 = std::max(y1, p.v[i][1]);
        }
        if (x1 <= 0 || x0 >= 256 || y1 <= 0 || y0 >= 192) return void(g.beyond++);
    }
    g.vertex_count += nv;
}

static void vertex() {
    // position through the clip matrix
    const vf4 at = through(g.vx, g.vy, g.vz, clipm());
    if (((g.teximage >> 30) & 3) == 3) texcoord_from(3);
    u8 *const o = g.order;
    Vertex &v = g.strip[o[g.nstrip++]];
    memcpy(&v.x, &at, 16);
    v.sw = 0;
    v.r = g.cr, v.g = g.cg, v.b = g.cb;
    v.s = g.out_s, v.t = g.out_t;
    v.out = beyond(at, vf(1));
    const int full = g.prim & 1 ? 4 : 3;
    if (g.nstrip < full) return;
    Vertex *const q[4] = {&g.strip[o[0]], &g.strip[o[1]], &g.strip[o[2]], &g.strip[o[3]]};
    switch (g.prim) {
    case 0:  // triangles
    case 1:  // quads
        add_polygon(q, full), g.nstrip = 0;
        break;
    case 2: {  // triangle strip
        Vertex *const odd[3] = {q[1], q[0], q[2]};
        add_polygon(g.strip_count++ & 1 ? odd : q, 3);
        const u8 first = o[0];
        o[0] = o[1], o[1] = o[2], o[2] = first, g.nstrip = 2;
        break;
    }
    case 3: {  // quad strip: 0 1 3 2, then on in pairs
        Vertex *const quad[4] = {q[0], q[1], q[3], q[2]};
        add_polygon(quad, 4);
        std::swap(o[0], o[2]), std::swap(o[1], o[3]), g.nstrip = 2;
        break;
    }
    }
}

static void box_test(const u32 *p) {
    const float x = (s16)p[0] / 4096.f, y = (s16)(p[0] >> 16) / 4096.f, z = (s16)p[1] / 4096.f;
    const float w = (s16)(p[1] >> 16) / 4096.f, h = (s16)p[2] / 4096.f, dd = (s16)(p[2] >> 16) / 4096.f;
    float c[8][4];
    const Mtx &cm = clipm();
    for (int i = 0; i < 8; i++) {
        const float px = x + ((i & 1) ? w : 0), py = y + ((i & 2) ? h : 0), pz = z + ((i & 4) ? dd : 0);
        for (int j = 0; j < 4; j++) c[i][j] = px * cm[j] / 4096.f + py * cm[4 + j] / 4096.f + pz * cm[8 + j] / 4096.f + cm[12 + j] / 4096.f;
    }
    // outside: all corners beyond one plane
    bool inside = true;
    for (int axis = 0; axis < 3 && inside; axis++)
        for (int sgn = -1; sgn <= 1 && inside; sgn += 2) {
            const float far = reach(axis);
            bool all_out = true;
            for (int i = 0; i < 8; i++)
                if (sgn * c[i][axis] <= c[i][3] * far) all_out = false;
            if (all_out) inside = false;
        }
    g.box_result = inside;
}

static void command_run(u32 cmd, const u32 *p);
#ifdef DS_PROF
}  // namespace
extern double prof_ms[8];
namespace {
static void command(u32 cmd, const u32 *p) {  // (the profiling build: the geometry's time, as prof_ms[7])
    const auto t0 = std::chrono::steady_clock::now();
    command_run(cmd, p);
    prof_ms[7] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
#else
static inline void command(u32 cmd, const u32 *p) { command_run(cmd, p); }
#endif
static void command_run(u32 cmd, const u32 *p) {
    switch (cmd) {
    case 0x10: g.mode = p[0] & 3; break;
    case 0x11:
        if (g.mode == 0) {
            if (g.proj_sp >= 1) g.stack_error = true;
            else memcpy(g.proj_stack[0], g.proj, sizeof(Mtx)), g.proj_sp = 1;
        } else if (g.mode == 3) {
            memcpy(g.tex_stack[0], g.tex, sizeof(Mtx)), g.tex_sp = 1;
        } else {
            if (g.pos_sp >= 31) g.stack_error = true;
            memcpy(g.pos_stack[g.pos_sp & 31], g.pos, sizeof(Mtx));
            memcpy(g.vec_stack[g.pos_sp & 31], g.vec, sizeof(Mtx));
            g.pos_sp = std::min(g.pos_sp + 1, 31);
        }
        break;
    case 0x12:
        if (g.mode == 0) {
            if (g.proj_sp) g.proj_sp = 0;
            memcpy(g.proj, g.proj_stack[0], sizeof(Mtx));
            update_clip();
        } else if (g.mode == 3) {
            memcpy(g.tex, g.tex_stack[0], sizeof(Mtx));
        } else {
            const int n = (int)((s32)(p[0] << 26) >> 26);
            g.pos_sp -= n;
            if (g.pos_sp < 0 || g.pos_sp > 31) g.stack_error = true, g.pos_sp = std::clamp(g.pos_sp, 0, 31);
            memcpy(g.pos, g.pos_stack[g.pos_sp & 31], sizeof(Mtx));
            memcpy(g.vec, g.vec_stack[g.pos_sp & 31], sizeof(Mtx));
            update_clip();
        }
        break;
    case 0x13:
        if (g.mode == 0) memcpy(g.proj_stack[0], g.proj, sizeof(Mtx));
        else if (g.mode == 3) memcpy(g.tex_stack[0], g.tex, sizeof(Mtx));
        else {
            const int i = p[0] & 31;
            memcpy(g.pos_stack[i], g.pos, sizeof(Mtx));
            memcpy(g.vec_stack[i], g.vec, sizeof(Mtx));
        }
        break;
    case 0x14:
        if (g.mode == 0) memcpy(g.proj, g.proj_stack[0], sizeof(Mtx));
        else if (g.mode == 3) memcpy(g.tex, g.tex_stack[0], sizeof(Mtx));
        else {
            const int i = p[0] & 31;
            memcpy(g.pos, g.pos_stack[i], sizeof(Mtx));
            memcpy(g.vec, g.vec_stack[i], sizeof(Mtx));
        }
        if (g.mode != 3) update_clip();
        break;
    case 0x15: {
        Mtx m;
        identity(m);
        load(m);
        break;
    }
    case 0x16: {
        Mtx m;
        for (int i = 0; i < 16; i++) m[i] = (s32)p[i];
        load(m);
        break;
    }
    case 0x17: {
        Mtx m;
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 3; c++) m[r * 4 + c] = (s32)p[r * 3 + c];
            m[r * 4 + 3] = r == 3 ? 0x1000 : 0;
        }
        load(m);
        break;
    }
    case 0x18: {
        Mtx m;
        for (int i = 0; i < 16; i++) m[i] = (s32)p[i];
        mult(m);
        break;
    }
    case 0x19: {
        Mtx m;
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 3; c++) m[r * 4 + c] = (s32)p[r * 3 + c];
            m[r * 4 + 3] = r == 3 ? 0x1000 : 0;
        }
        mult(m);
        break;
    }
    case 0x1a: {
        Mtx m;
        identity(m);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) m[r * 4 + c] = (s32)p[r * 3 + c];
        mult(m);
        break;
    }
    case 0x1b: {  // scale: the position matrix only, in mode 2 (each of the first three rows times its factor)
        Mtx &t = g.mode == 2 ? g.pos : current();
        for (int i = 0; i < 3; i++) {
            const s64 f = (s32)p[i];
            for (int j = 0; j < 4; j++) t[i * 4 + j] = (s32)((f * t[i * 4 + j]) >> 12);
        }
        if (g.mode != 3) update_clip();
        break;
    }
    case 0x1c: {  // translate: the last row gains the others times the offsets
        auto tr = [&](Mtx &t) {
            const s64 x = (s32)p[0], y = (s32)p[1], z = (s32)p[2];
            for (int j = 0; j < 4; j++) t[12 + j] = (s32)((x * t[j] + y * t[4 + j] + z * t[8 + j] + 0x1000ll * t[12 + j]) >> 12);
        };
        if (g.mode == 2) tr(g.pos), tr(g.vec);
        else tr(current());
        if (g.mode != 3) update_clip();
        break;
    }
    case 0x20: set_color((u16)p[0]); break;
    case 0x21: {
        g.normal[0] = (s32)(p[0] << 22) >> 19;  // 1.9 to 20.12... (s10 << 3)
        g.normal[1] = (s32)((p[0] >> 10) << 22) >> 19;
        g.normal[2] = (s32)((p[0] >> 20) << 22) >> 19;
        if (((g.teximage >> 30) & 3) == 2) texcoord_from(2);
        if (g.polyattr_cur & 15) lighting();
        break;
    }
    case 0x22:
        g.ts = (s16)p[0], g.tt = (s16)(p[0] >> 16);
        texcoord_from(((g.teximage >> 30) & 3) == 1 ? 1 : 0);
        break;
    case 0x23:
        g.vx = (s16)p[0], g.vy = (s16)(p[0] >> 16), g.vz = (s16)p[1];
        vertex();
        break;
    case 0x24:
        g.vx = (s16)((p[0] & 0x3ff) << 6), g.vy = (s16)(((p[0] >> 10) & 0x3ff) << 6), g.vz = (s16)(((p[0] >> 20) & 0x3ff) << 6);
        vertex();
        break;
    case 0x25: g.vx = (s16)p[0], g.vy = (s16)(p[0] >> 16); vertex(); break;
    case 0x26: g.vx = (s16)p[0], g.vz = (s16)(p[0] >> 16); vertex(); break;
    case 0x27: g.vy = (s16)p[0], g.vz = (s16)(p[0] >> 16); vertex(); break;
    case 0x28:
        g.vx = (s16)(g.vx + ((s16)((p[0] & 0x3ff) << 6) >> 6));
        g.vy = (s16)(g.vy + ((s16)(((p[0] >> 10) & 0x3ff) << 6) >> 6));
        g.vz = (s16)(g.vz + ((s16)(((p[0] >> 20) & 0x3ff) << 6) >> 6));
        vertex();
        break;
    case 0x29: g.polyattr = p[0]; break;
    case 0x2a: g.teximage = p[0]; break;
    case 0x2b: g.pltt = p[0] & 0x1fff; break;
    case 0x30:
        g.diffuse = p[0] & 0x7fff, g.ambient = (p[0] >> 16) & 0x7fff;
        material_floats();
        if (p[0] & 0x8000) set_color(g.diffuse);
        break;
    case 0x31:
        g.specular = p[0] & 0x7fff, g.emission = (p[0] >> 16) & 0x7fff;
        g.use_shine = p[0] & 0x8000;
        material_floats();
        break;
    case 0x32: {
        const int i = p[0] >> 30;
        s32 l[3] = {(s32)(p[0] << 22) >> 19, (s32)((p[0] >> 10) << 22) >> 19, (s32)((p[0] >> 20) << 22) >> 19};
        for (int j = 0; j < 3; j++) {
            s64 s = 0;
            for (int k = 0; k < 3; k++) s += (s64)l[k] * g.vec[k * 4 + j];
            g.light_dir[i][j] = (s32)(s >> 12);
        }
        light_floats(i);
        break;
    }
    case 0x33: g.light_col[p[0] >> 30] = p[0] & 0x7fff, light_floats(p[0] >> 30); break;
    case 0x34:
        for (int i = 0; i < 32; i++)
            for (int k = 0; k < 4; k++) g.shine[i * 4 + k] = (u8)(p[i] >> (8 * k));
        break;
    case 0x40:
        g.prim = p[0] & 3;
        g.nstrip = 0, g.strip_count = 0;
        g.polyattr_cur = g.polyattr;
        break;
    case 0x41: break;
    case 0x50:
        g.swap_pending = true;
        g.swap_param = p[0];
        break;
    case 0x60:
        g.vx1 = p[0] & 0xff, g.vy1 = (p[0] >> 8) & 0xff, g.vx2 = (p[0] >> 16) & 0xff, g.vy2 = (p[0] >> 24) & 0xff;
        for (Vertex &v : g.strip) v.sw = 0;
        break;
    case 0x70: box_test(p); break;
    case 0x71: {
        g.vx = (s16)p[0], g.vy = (s16)(p[0] >> 16), g.vz = (s16)p[1];
        const s64 x = g.vx, y = g.vy, z = g.vz;
        const Mtx &cm = clipm();
        for (int j = 0; j < 4; j++) g.pos_result[j] = (s32)((x * cm[j] + y * cm[4 + j] + z * cm[8 + j] + 0x1000ll * cm[12 + j]) >> 12);
        break;
    }
    case 0x72: {
        const s32 n[3] = {(s32)(p[0] << 22) >> 19, (s32)((p[0] >> 10) << 22) >> 19, (s32)((p[0] >> 20) << 22) >> 19};
        for (int j = 0; j < 3; j++) {
            s64 s = 0;
            for (int k = 0; k < 3; k++) s += (s64)n[k] * g.vec[k * 4 + j];
            g.vec_result[j] = (s16)((s32)(s >> 12) << 4 >> 4);
        }
        break;
    }
    default: break;
    }
}

static void feed_param(u32 cmd, u32 v) {
    // a parameter of the command being collected; the command runs when it has them all
    g.params[g.nparams++] = v;
    if (g.nparams >= NPARAMS[cmd & 0xff]) {
        command(cmd, g.params);
        g.nparams = 0;
        g.cur = 0;
    }
}

// a command of the packed word is done: the next one
static void next_command() {
    g.cmds >>= 8, g.ncmds--;
    while (g.ncmds) {
        const u32 c = g.cmds & 0xff;
        if (c == 0) {
            g.cmds >>= 8, g.ncmds--;
            continue;
        }
        if (NPARAMS[c] == 0) {
            command(c, nullptr);
            g.cmds >>= 8, g.ncmds--;
            continue;
        }
        g.cur = c, g.nparams = 0;
        break;
    }
}

static void fifo_word(u32 v) {
    if (g.ncmds == 0) {
        // a new packed word: up to four commands; those with no parameters run at once
        g.cmds = v;
        g.ncmds = 4;
        while (g.ncmds && (g.cmds & 0xff) == 0) g.cmds >>= 8, g.ncmds--;  // (nops; a trailing zero byte ends it)
        while (g.ncmds) {
            const u32 c = g.cmds & 0xff;
            if (c && NPARAMS[c] == 0) {
                command(c, nullptr);
                g.cmds >>= 8, g.ncmds--;
                while (g.ncmds && (g.cmds & 0xff) == 0) g.cmds >>= 8, g.ncmds--;
                continue;
            }
            break;
        }
        if (g.ncmds) g.cur = g.cmds & 0xff, g.nparams = 0;
        return;
    }
    feed_param(g.cur, v);
    if (g.cur == 0) next_command();
}

// ---------------------------------------------------------------- rendering
// (a picture's texture and palette memory as it was when it was drawn: Frame3D, unmapped slots there as zeros)
static const u8 *tex_at(const Frame3D &f, u32 a) { return f.tex + (a & 0x7ffff); }
static u16 texpal(const Frame3D &f, u32 a) {
    u16 v;
    memcpy(&v, f.pal + (a & 0x1fffe), 2);
    return v;
}

// a texel: BGR555 in the low bits, alpha 0-31 above (bit 16 on)
static u32 texel(const Frame3D &d, u32 tex, u32 pltt, int s, int t) {
    const int fmt = (tex >> 26) & 7;
    const int w = 8 << ((tex >> 20) & 7), h = 8 << ((tex >> 23) & 7);
    auto wrap = [](int v, int size, bool rep, bool flip) {
        if (rep) {
            if (flip) {
                const int period = size * 2;
                v = ((v % period) + period) % period;
                if (v >= size) v = period - 1 - v;
            } else {
                v &= size - 1;
            }
        } else {
            v = std::clamp(v, 0, size - 1);
        }
        return v;
    };
    s = wrap(s, w, (tex >> 16) & 1, (tex >> 18) & 1);
    t = wrap(t, h, (tex >> 17) & 1, (tex >> 19) & 1);
    const u32 base = (tex & 0xffff) << 3;
    const u32 pbase = pltt << 4;
    const bool t0 = (tex >> 29) & 1;
    const int i = t * w + s;
    switch (fmt) {
    case 1: {
        const u8 *p = tex_at(d, base + i);
        const u8 b = p ? *p : 0;
        const int a3 = b >> 5;
        return texpal(d, pbase + (b & 31) * 2) | (u32)((a3 << 2) + (a3 >> 1)) << 16;
    }
    case 2: {
        const u8 *p = tex_at(d, base + i / 4);
        const int idx = p ? (*p >> ((i & 3) * 2)) & 3 : 0;
        if (t0 && !idx) return 0;
        return texpal(d, (pltt << 3) + idx * 2) | 31u << 16;
    }
    case 3: {
        const u8 *p = tex_at(d, base + i / 2);
        const int idx = p ? (*p >> ((i & 1) * 4)) & 15 : 0;
        if (t0 && !idx) return 0;
        return texpal(d, pbase + idx * 2) | 31u << 16;
    }
    case 4: {
        const u8 *p = tex_at(d, base + i);
        const int idx = p ? *p : 0;
        if (t0 && !idx) return 0;
        return texpal(d, pbase + idx * 2) | 31u << 16;
    }
    case 5: {
        const u32 blk = (t >> 2) * (w >> 2) + (s >> 2);
        const u32 ba = base + blk * 4;
        const u8 *p = tex_at(d, ba + (t & 3));
        const int idx = p ? (*p >> ((s & 3) * 2)) & 3 : 0;
        u32 ia = ((ba & 0x1ffff) >> 1) + 0x20000;
        if ((ba >> 17) == 2) ia += 0x10000;
        const u8 *q = tex_at(d, ia);
        const u16 info = q ? (u16)(q[0] | q[1] << 8) : 0;
        const u32 pa = pbase + (info & 0x3fff) * 4;
        const int mode = info >> 14;
        auto c = [&](int k) { return texpal(d, pa + k * 2); };
        auto mix = [](u16 a, u16 b, int wa, int wb, int div) {
            u16 r = 0;
            for (int sh = 0; sh < 15; sh += 5) r |= (u16)((((a >> sh) & 31) * wa + ((b >> sh) & 31) * wb) / div) << sh;
            return r;
        };
        switch (idx) {
        case 0: return c(0) | 31u << 16;
        case 1: return c(1) | 31u << 16;
        case 2:
            if (mode == 1) return mix(c(0), c(1), 1, 1, 2) | 31u << 16;
            if (mode == 3) return mix(c(0), c(1), 5, 3, 8) | 31u << 16;
            return c(2) | 31u << 16;
        default:
            if (mode == 2) return c(3) | 31u << 16;
            if (mode == 3) return mix(c(0), c(1), 3, 5, 8) | 31u << 16;
            return 0;
        }
    }
    case 6: {
        const u8 *p = tex_at(d, base + i);
        const u8 b = p ? *p : 0;
        return texpal(d, pbase + (b & 7) * 2) | (u32)(b >> 3) << 16;
    }
    case 7: {
        const u8 *p = tex_at(d, base + i * 2);
        const u16 v = p ? (u16)(p[0] | p[1] << 8) : 0;
        return (v & 0x7fff) | (v & 0x8000 ? 31u << 16 : 0);
    }
    default: return 0x7fff | 31u << 16;
    }
}

// A polygon's texture as its pixels read it: what texel works out for each of them, once
struct Tex {
    const Frame3D *f;
    const u8 *at;   // the texture memory, whole
    u32 base, pbase;
    int fmt, w, h, wshift;
    bool rs, rt, fs, ft, t0;  // repeated, flipped, colour 0 clear
    u32 tex, pltt;
};
static Tex tex_of(const Frame3D &f, u32 tex, u32 pltt) {
    Tex q;
    q.f = &f, q.at = f.tex, q.tex = tex, q.pltt = pltt;
    q.base = (tex & 0xffff) << 3;
    q.fmt = (tex >> 26) & 7;
    q.pbase = q.fmt == 2 ? pltt << 3 : pltt << 4;
    q.wshift = 3 + ((tex >> 20) & 7);
    q.w = 1 << q.wshift, q.h = 8 << ((tex >> 23) & 7);
    q.rs = (tex >> 16) & 1, q.rt = (tex >> 17) & 1, q.fs = (tex >> 18) & 1, q.ft = (tex >> 19) & 1, q.t0 = (tex >> 29) & 1;
    return q;
}
static inline int wrap1(int v, int size, bool rep, bool flip) {
    if (!rep) return std::clamp(v, 0, size - 1);
    if (flip) {  // (a power of two: there and back again)
        v &= size * 2 - 1;
        return v >= size ? size * 2 - 1 - v : v;
    }
    return v & (size - 1);
}
static inline u32 fetch(const Tex &q, int s, int t) {
    if (q.fmt == 5) return texel(*q.f, q.tex, q.pltt, s, t);  // (the compressed ones)
    s = wrap1(s, q.w, q.rs, q.fs), t = wrap1(t, q.h, q.rt, q.ft);
    const u32 i = (u32)(t << q.wshift) + (u32)s;
    int idx;
    switch (q.fmt) {
    case 1: {
        const u8 b = q.at[(q.base + i) & 0x7ffff];
        const int a3 = b >> 5;
        return texpal(*q.f, q.pbase + (b & 31) * 2) | (u32)((a3 << 2) + (a3 >> 1)) << 16;
    }
    case 2: idx = (q.at[(q.base + i / 4) & 0x7ffff] >> ((i & 3) * 2)) & 3; break;
    case 3: idx = (q.at[(q.base + i / 2) & 0x7ffff] >> ((i & 1) * 4)) & 15; break;
    case 4: idx = q.at[(q.base + i) & 0x7ffff]; break;
    case 6: {
        const u8 b = q.at[(q.base + i) & 0x7ffff];
        return texpal(*q.f, q.pbase + (b & 7) * 2) | (u32)(b >> 3) << 16;
    }
    default: {  // 7
        const u8 *p = q.at + ((q.base + i * 2) & 0x7ffff);
        const u16 v = (u16)(p[0] | p[1] << 8);
        return (v & 0x7fff) | (v & 0x8000 ? 31u << 16 : 0);
    }
    }
    if (q.t0 && !idx) return 0;
    return texpal(*q.f, q.pbase + idx * 2) | 31u << 16;
}

// four pixels at a time (the compiler's own vectors: NEON on the console, SSE here)
typedef float f4 __attribute__((vector_size(16)));
typedef s32 i4 __attribute__((vector_size(16)));
static inline f4 all(float v) { return f4{v, v, v, v}; }
static inline i4 alli(s32 v) { return i4{v, v, v, v}; }
static inline i4 to_int(f4 v) { return __builtin_convertvector(v, i4); }
static inline f4 to_float(i4 v) { return __builtin_convertvector(v, f4); }
static inline i4 floor4(f4 v) {
    const i4 i = to_int(v);
    return i + (to_float(i) > v);  // (true is -1)
}
static inline bool none(i4 m) {
    u64 q[2];
    memcpy(q, &m, 16);
    return !(q[0] | q[1]);
}
static inline i4 clamp255(i4 v) {
    v = v & (v > 0);
    const i4 over = v > 255;
    return (v & ~over) | (over & 255);
}

// The picture drawn from its snapshot (Frame3D): here, or on another core while the next frame runs (Ds::job3d_start)
// (lines ylo to yhi - 1 alone: the picture is drawn in bands, shared by the core drawing it and the one that needs it, see finish)
static void render(const Frame3D &f, int ylo = 0, int yhi = 192) {
    const u16 disp3d = f.disp3d;
    const bool tex_on = disp3d & 1, highlight = disp3d & 2, alpha_test = disp3d & 4, blending = disp3d & 8;
    const bool wbuf = f.wbuf;
    const int least = alpha_test ? std::max<int>(f.alpha_ref, 0) : 0;  // (a pixel needs more alpha than this)
    // clear
    const u32 cc = f.clear_color;
    const u32 cr = (cc & 31) << 3, cg = ((cc >> 5) & 31) << 3, cb = ((cc >> 10) & 31) << 3;
    const u32 ca = (f.clear_alpha & 31);
    const u32 clear = ca << 24 | cb << 16 | cg << 8 | cr;
    const float cd = wbuf ? 1e30f : ((f.clear_depth & 0x7fff) * 0x200 + 0x1ff) / (float)0xffffff;
    for (int i = ylo * 256; i < yhi * 256; i++) g.fb[i] = clear, g.depth[i] = cd;
    static const f4 STEP = {0, 1, 2, 3};
    // opaque first, then translucent
    for (int pass = 0; pass < 2; pass++) {
        for (int pi = 0; pi < f.npolys; pi++) {
            const Poly3D &p = f.polys[pi];
            if (p.translucent != (pass == 1)) continue;
            const int mode = (p.attr >> 4) & 3;
            if (mode == 3) continue;  // shadow polygons: not yet
            float ymin = 1e9f, ymax = -1e9f;
            for (int k = 0; k < p.nv; k++) ymin = std::min(ymin, p.v[k][1]), ymax = std::max(ymax, p.v[k][1]);
            const int y0 = std::max(0, (int)ceilf(ymin - 0.5f)), y1 = std::min(191, (int)floorf(ymax - 0.5f));
            if (y1 < ylo || y0 >= yhi || y0 > y1) continue;
            const int alpha = (p.attr >> 16) & 31;
            const bool wire = alpha == 0;
            const bool textured = tex_on && ((p.tex >> 26) & 7);
            const Tex tx4 = tex_of(f, p.tex, p.pltt);
            const bool depth_equal = (p.attr >> 14) & 1;
            const bool write_depth = !p.translucent || ((p.attr >> 11) & 1);
            const int a5p = wire ? 31 : alpha;
            // each corner's 1/w, and its colour and texture place over w
            float iwv[10], atv[10][5];
            for (int k = 0; k < p.nv; k++) {
                iwv[k] = 1 / p.v[k][3];
                for (int q = 0; q < 5; q++) atv[k][q] = p.v[k][4 + q] * iwv[k];
            }
            for (int y = std::max(y0, ylo); y <= std::min(y1, yhi - 1); y++) {
                const float fy = y + 0.5f;
                // the polygon's span on this line: its edges crossing fy
                float xl = 1e9f, xr = -1e9f;
                float al[5], ar[5];  // r/w, g/w, b/w, s/w, t/w: interpolated at each end
                float lw = 0, rw = 0, lz = 0, rz = 0;
                for (int k = 0; k < p.nv; k++) {
                    const int kb = k + 1 == p.nv ? 0 : k + 1;
                    const float *a = p.v[k], *b = p.v[kb];  // (sx, sy, sz, sw, r, g, b, s, t)
                    if ((a[1] <= fy && b[1] > fy) || (b[1] <= fy && a[1] > fy)) {
                        const float t = (fy - a[1]) / (b[1] - a[1]);
                        const float x = a[0] + (b[0] - a[0]) * t;
                        const bool left = x < xl, right = x > xr;
                        if (!left && !right) continue;
                        const float iw = iwv[k] + (iwv[kb] - iwv[k]) * t;
                        const float z = a[2] + (b[2] - a[2]) * t;
                        float at[5];
                        for (int q = 0; q < 5; q++) at[q] = atv[k][q] + (atv[kb][q] - atv[k][q]) * t;
                        if (left) xl = x, lw = iw, lz = z, memcpy(al, at, sizeof at);
                        if (right) xr = x, rw = iw, rz = z, memcpy(ar, at, sizeof at);
                    }
                }
                if (xl > xr) continue;
                const int x0 = std::max(0, (int)ceilf(xl - 0.5f)), x1 = std::min(255, (int)floorf(xr - 0.5f));
                const float inv_span = 1.0f / (xr - xl > 0.0001f ? xr - xl : 0.0001f);
                const bool ends = wire && y != y0 && y != y1;  // (an outline: this line's two ends alone)
                for (int x = x0; x <= x1; x += 4) {
                    const int n = std::min(4, x1 - x + 1), i = y * 256 + x;
                    i4 on = n == 4 ? alli(-1) : i4{-1, n > 1 ? -1 : 0, n > 2 ? -1 : 0, 0};
                    if (ends)
                        for (int k = 0; k < n; k++)
                            if (x + k != x0 && x + k != x1) on[k] = 0;
                    const f4 t = (all((float)x) + STEP + 0.5f - xl) * inv_span;
                    const f4 iw = lw + (rw - lw) * t;
                    f4 was;
                    if (n == 4) memcpy(&was, g.depth + i, 16);
                    else {
                        was = all(0);
                        for (int k = 0; k < n; k++) was[k] = g.depth[i + k];
                    }
                    f4 w, dv;
                    if (wbuf) dv = w = 1.0f / iw;
                    else dv = (lz + (rz - lz) * t) * 0.5f + 0.5f;
                    if (depth_equal) {
                        const f4 off = dv - was;
                        on &= ~((off > 0.002f) | (off < -0.002f));
                    } else {
                        on &= ~(dv >= was);
                    }
                    if (none(on)) continue;
                    if (!wbuf) w = 1.0f / iw;
                    f4 r = (al[0] + (ar[0] - al[0]) * t) * w, gg = (al[1] + (ar[1] - al[1]) * t) * w, b = (al[2] + (ar[2] - al[2]) * t) * w;
                    i4 a5 = alli(a5p);
                    i4 tx = alli(0);
                    if (textured) {
                        const i4 s = floor4((al[3] + (ar[3] - al[3]) * t) * w), tt = floor4((al[4] + (ar[4] - al[4]) * t) * w);
                        for (int k = 0; k < n; k++)
                            if (on[k]) tx[k] = (s32)fetch(tx4, s[k], tt[k]);
                    }
                    if (textured && mode == 0) {  // (nearly every pixel)
                        const f4 trr = to_float(tx & 31), tg = to_float((tx >> 5) & 31), tb = to_float((tx >> 10) & 31);
                        r = (trr + 1) * (r + 1) / 32.0f - 1, gg = (tg + 1) * (gg + 1) / 32.0f - 1, b = (tb + 1) * (b + 1) / 32.0f - 1;
                        a5 = ((((tx >> 16) & 31) + 1) * (a5 + 1) - 1) >> 5;
                    } else if (textured || mode == 2) {
                        for (int k = 0; k < n; k++) {
                            if (!on[k]) continue;
                            float r1 = r[k], g1 = gg[k], b1 = b[k];
                            const u16 tc = mode == 2 ? f.toon[std::clamp((int)r1, 0, 31)] : 0;
                            const float cr1 = (float)(tc & 31), cg1 = (float)((tc >> 5) & 31), cb1 = (float)((tc >> 10) & 31);
                            if (textured) {
                                const u32 q = (u32)tx[k];
                                const int ta = (q >> 16) & 31;
                                const float trr = (float)(q & 31), tg = (float)((q >> 5) & 31), tb = (float)((q >> 10) & 31);
                                if (mode == 1) {  // decal
                                    const float m = ta / 31.f;
                                    r1 = trr * m + r1 * (1 - m), g1 = tg * m + g1 * (1 - m), b1 = tb * m + b1 * (1 - m);
                                } else {
                                    if (highlight) r1 = trr * r1 / 31 + cr1, g1 = tg * g1 / 31 + cg1, b1 = tb * b1 / 31 + cb1;
                                    else r1 = trr * cr1 / 31.f, g1 = tg * cg1 / 31.f, b1 = tb * cb1 / 31.f;
                                    a5[k] = ((ta + 1) * (a5p + 1) - 1) / 32;
                                }
                            } else if (highlight) {
                                r1 += cr1, g1 += cg1, b1 += cb1;
                            } else {
                                r1 = cr1, g1 = cg1, b1 = cb1;
                            }
                            r[k] = r1, gg[k] = g1, b[k] = b1;
                        }
                    }
                    on &= a5 > least;
                    if (none(on)) continue;
                    const i4 ri = clamp255(to_int(r * 8.25f)), gi = clamp255(to_int(gg * 8.25f)), bi = clamp255(to_int(b * 8.25f));
                    i4 out = a5 << 24 | bi << 16 | gi << 8 | ri;
                    i4 dst;
                    if (n == 4) memcpy(&dst, g.fb + i, 16);
                    else {
                        dst = alli(0);
                        for (int k = 0; k < n; k++) dst[k] = (s32)g.fb[i + k];
                    }
                    if (blending) {
                        const i4 da = (dst >> 24) & 255;
                        const i4 mix = on & (a5 < 31) & (da != 0);
                        if (!none(mix)) {
                            const i4 sa = a5 + 1, ia = 31 - a5;
                            const i4 mr = (ri * sa + (dst & 255) * ia) >> 5, mg = (gi * sa + ((dst >> 8) & 255) * ia) >> 5,
                                     mb = (bi * sa + ((dst >> 16) & 255) * ia) >> 5;
                            const i4 more = a5 > da;
                            const i4 ma = (a5 & more) | (da & ~more);
                            out = (out & ~mix) | ((ma << 24 | mb << 16 | mg << 8 | mr) & mix);
                        }
                    }
                    out = (out & on) | (dst & ~on);
                    const f4 deep = (f4)(((i4)dv & on) | ((i4)was & ~on));
                    if (n == 4) {
                        memcpy(g.fb + i, &out, 16);
                        if (write_depth) memcpy(g.depth + i, &deep, 16);
                    } else {
                        for (int k = 0; k < n; k++) {
                            g.fb[i + k] = (u32)out[k];
                            if (write_depth) g.depth[i + k] = deep[k];
                        }
                    }
                }
            }
        }
    }
}

}  // namespace

// the pictures' polygons, kept for a GPU (Frame3D): a ring of four, each with its serial, so one still being drawn elsewhere when
// it's reused is seen to be gone (gpu3d_snapshot gives null). 7 MB: taken when a game starts (gpu3d_reset), not with the program, which
// may be playing a 3DS game
static Frame3D *snaps;
static u32 serial = 0;

namespace {
beyond3d::Beyond flat_places;
// A flat picture: the places made of squares it has are kept, and what is known past the screen's edges is added to it
void add_beside(Ds &d, Frame3D &f) {
    const int s = (d.powcnt1 & 0x8000) ? 0 : 1;  // (the screen it is on)
    f.beside = false;
    if (f.deep || !f.textured || d.cpu3d || d.capturing || !d.remember[s] || !(d.around[s].x || d.around[s].y) || !(f.around.x || f.around.y)) return void(flat_places.active = false);
    static std::vector<u8> grid;
    const int was = f.npolys;
    flat_places.learn(f, f.around, grid);
    f.beside = flat_places.more;
    if (!g.beyond_was) return;
    // (what the game puts past the edges that isn't such a place: not seen on a DS, and it may be there to be out of sight)
    int n = 0;
    for (int i = 0; i < f.npolys; i++) {
        const Poly3D &p = f.polys[i];
        bool in = i >= was || grid[(size_t)i];
        if (!in) {
            float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
            for (int k = 0; k < p.nv; k++) x0 = std::min(x0, p.v[k][0]), x1 = std::max(x1, p.v[k][0]), y0 = std::min(y0, p.v[k][1]), y1 = std::max(y1, p.v[k][1]);
            in = x1 > 0 && x0 < 256 && y1 > 0 && y0 < 192;
        }
        if (!in) continue;
        if (n != i) f.polys[n] = p;
        n++;
    }
    f.npolys = n;
}

void snapshot(Ds &d, u16 disp3d, bool wbuf) {
    Frame3D &f = snaps[(serial + 1) & 3];
    f.serial = 0;  // (being written)
    f.disp3d = disp3d, f.wbuf = wbuf;
    f.clear_color = g.clear_color, f.clear_alpha = g.clear_alpha, f.clear_depth = g.clear_depth;
    f.alpha_ref = g.alpha_ref;
    memcpy(f.toon, g.toon, sizeof f.toon);
    f.around = g.around_was, f.deep = false;
    int n = 0;
    bool textured = false;
    for (const Poly &p : g.render_polys) {
        if (n >= k_polys) break;
        if (((p.attr >> 4) & 3) == 3) continue;  // (shadow polygons: not drawn yet)
        Poly3D &o = f.polys[n++];
        o.flat = p.flat, f.deep |= !p.flat;
        o.nv = (u8)p.nv, o.translucent = p.translucent, o.attr = p.attr, o.tex = p.tex, o.pltt = p.pltt;
        textured |= ((p.tex >> 26) & 7) != 0;
        memcpy(o.v, p.v, sizeof p.v[0] * (size_t)p.nv);
    }
    f.npolys = n;
    f.textured = textured && (disp3d & 1);
    if (f.textured) {
        // (most games leave their textures where they are for whole scenes: 640 KB that needn't be copied again for each picture)
        u64 all = 0xcbf29ce484222325ull;
        auto slot = [&](u8 *to, u32 size, u32 m, u32 &from, u32 &stamp) {
            const int b = m == ~0u ? -1 : k_bank_of[m >> 14];
            const u32 now = b < 0 ? 0 : d.bank_stamp[b];
            if (from != m || stamp != now || (b >= 0 && b == d.cap_bank)) {
                if (b < 0) memset(to, 0, size);
                else memcpy(to, d.vram + m, size);
                from = m, stamp = now;
            }
            all = (all ^ m ^ (u64)now << 32) * 0x100000001b3ull, all ^= all >> 29;
        };
        for (int i = 0; i < 4; i++) slot(f.tex + i * 0x20000, 0x20000, d.map_tex[i], f.tex_from[i], f.tex_stamp[i]);
        for (int i = 0; i < 8; i++) slot(f.pal + i * 0x4000, 0x4000, d.map_texpal[i], f.pal_from[i], f.pal_stamp[i]);
        f.textures = all;
    }
    add_beside(d, f);
    __atomic_store_n(&f.serial, serial + 1, __ATOMIC_RELEASE);
    serial++;
}
}  // namespace

u32 gpu3d_serial() { return g.have_picture ? serial : 0; }
bool gpu3d_deep() { return g.have_picture && snaps[serial & 3].deep; }
bool gpu3d_beside() { return g.have_picture && snaps[serial & 3].beside; }

void gpu3d_see_through(u8 *lines, u8 (*span)[2]) {
    const Frame3D &f = snaps[serial & 3];
    // a see-through clear, smoothed edges or fog: anywhere; a clear that isn't clear: everywhere
    const bool all = (f.clear_alpha > 0 && f.clear_alpha < 31) || (f.disp3d & 0x90);
    memset(lines, all ? 1 : 0, 192);
    const bool everywhere = f.clear_alpha > 0;
    for (int y = 0; y < 192; y++) span[y][0] = everywhere ? 0 : 255, span[y][1] = everywhere ? 255 : 0;
    for (int i = 0; i < f.npolys; i++) {
        const Poly3D &p = f.polys[i];
        if (!p.nv) continue;
        float x0 = p.v[0][0], x1 = x0, y0 = p.v[0][1], y1 = y0;
        for (int k = 1; k < p.nv; k++) {
            x0 = std::min(x0, p.v[k][0]), x1 = std::max(x1, p.v[k][0]);
            y0 = std::min(y0, p.v[k][1]), y1 = std::max(y1, p.v[k][1]);
        }
        // (6 pixels more each way: smoothed edges reach a little further, and the GPU draws it larger)
        const int a = std::max(0, (int)std::floor(y0) - 6), b = std::min(191, (int)std::ceil(y1) + 6);
        const int l = std::max(0, (int)std::floor(x0) - 6), r = std::min(255, (int)std::ceil(x1) + 6);
        if (a > b || l > r) continue;
        if (!all && p.translucent) memset(lines + a, 1, b - a + 1);
        if (everywhere) continue;
        for (int y = a; y <= b; y++) span[y][0] = (u8)std::min<int>(span[y][0], l), span[y][1] = (u8)std::max<int>(span[y][1], r);
    }
}
const Frame3D *gpu3d_snapshot(u32 s) {
    if (!s) return nullptr;
    const Frame3D &f = snaps[s & 3];
    return __atomic_load_n(&f.serial, __ATOMIC_ACQUIRE) == s ? &f : nullptr;
}

static bool drawing = false;  // (the picture being drawn on another core)
static void finish(Ds &d);

namespace geo { void sync(); void forget(); }
void gpu3d_reset(Ds &d) {
    if (!snaps) snaps = new Frame3D[4]();
    geo::sync(), geo::forget();
    finish(d);
    g.polys.clear();
    g.render_polys.clear();
    identity(g.proj), identity(g.pos), identity(g.vec), identity(g.tex);
    for (int i = 0; i < 4; i++) light_floats(i);
    material_floats();
    update_clip();
    g.pos_sp = g.proj_sp = g.tex_sp = 0;
    g.ncmds = 0, g.nparams = 0, g.cur = 0;
    g.have_picture = false;
    g.swap_pending = g.late = false;
    flat_places.forget();
}

static void port_word(u32 cmd, u32 v) {  // a write to a command's own port
    if (NPARAMS[cmd] == 0) {
        command(cmd, nullptr);
        return;
    }
    if (g.cur != cmd || g.ncmds) {
        g.cur = cmd, g.nparams = 0, g.ncmds = 0;
    }
    feed_param(cmd, v);
}

// ---------------------------------------------------------------- the geometry on a thread of its own
// (games send tens of thousands of words a frame: the matrices, vertices and lighting take milliseconds on the console's cores.
// The game's core only queues them; another works through them. The results are the same, in the same order: whatever reads
// the engine's state waits until the queue is empty.)
namespace geo {
enum { QN = 1 << 16 };
u64 *q;  // (QN of them, taken with the thread) the word, and in the top half 0 (the FIFO) or 0x100 | the command (its port)
std::atomic<u32> head{0}, tail{0};
std::atomic<bool> on{false}, quit{false};
std::atomic<u64> waited_ns{0};

inline void relax() {
#if defined(__aarch64__)
    asm volatile("yield");
#elif defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#endif
}
// SwapBuffers stops the engine until the next vblank: what comes after it waits here (the hardware's FIFO of 256 words, and then
// the processor held up: see gpu3d_stalled). Games ask the engine whether it's busy to know the frame has changed.
std::vector<u64> held;
std::atomic<u32> held_n{0};
bool stalled = false;
void run_now(u64 e);
inline void run1(u64 e) {
    if (__builtin_expect(g.swap_pending, 0)) {
        held.push_back(e);
        held_n.store((u32)held.size(), std::memory_order_relaxed);
        return;
    }
    run_now(e);
}
void release() {  // after the vblank's swap: on with them, to the next swap
    stalled = false;
    size_t i = 0;
    for (; i < held.size() && !g.swap_pending; i++) run_now(held[i]);
    held.erase(held.begin(), held.begin() + (ptrdiff_t)i);
    held_n.store((u32)held.size(), std::memory_order_relaxed);
}
void forget() { held.clear(), held_n = 0, stalled = false; }
void run_now(u64 e) {
    const u32 tag = (u32)(e >> 32), v = (u32)e;
    if (tag == 0) fifo_word(v);
    else port_word(tag & 0xff, v);
}
void worker(void *) {
    u32 t = tail.load(std::memory_order_relaxed);
    for (;;) {
        int spins = 0;
        while (head.load(std::memory_order_acquire) == t) {
            if (quit.load(std::memory_order_acquire)) return;
            if (++spins < 2000) {
                relax();
                continue;
            }
            // (nothing for a while: a short sleep, and a look again. No lock for the game's core to wake it with: a lock this
            // thread held while a busier one had its core would hold the game up as long)
            dsnap::nap();
        }
        const u32 h = head.load(std::memory_order_acquire);
        while (t != h) {
            run1(q[t & (QN - 1)]);
            t++;
            if (!(t & 63) || t == h) tail.store(t, std::memory_order_release);
        }
    }
}
inline void push(u64 e) {
    if (!on.load(std::memory_order_relaxed)) {
        run1(e);
        return;
    }
    const u32 h = head.load(std::memory_order_relaxed);
    while (h - tail.load(std::memory_order_acquire) >= QN) relax();  // (full: it's a frame and more behind)
    q[h & (QN - 1)] = e;
    head.store(h + 1, std::memory_order_release);
}
// until the worker has done all that's queued
void sync() {
    if (!on.load(std::memory_order_relaxed)) return;
    const u32 h = head.load(std::memory_order_relaxed);
    if (tail.load(std::memory_order_acquire) == h) return;
    const auto t0 = std::chrono::steady_clock::now();
    while (tail.load(std::memory_order_acquire) != h) relax();
    waited_ns.fetch_add((u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count(),
                        std::memory_order_relaxed);
}
}  // namespace geo

void gpu3d_geometry_thread(void (*spawn)(void (*run)(void *), void *arg, void *user), void *user) {
    if (geo::on) return;
    geo::quit = false;
    geo::head = geo::tail = 0;
    if (!geo::q) geo::q = new u64[geo::QN]();
    spawn(geo::worker, nullptr, user);
    geo::on = true;
}

void gpu3d_geometry_stop() {
    if (!geo::on) return;
    geo::sync();
    geo::on = false;
    geo::quit = true;
}

u64 gpu3d_geometry_waited_ns() { return geo::waited_ns.exchange(0, std::memory_order_relaxed); }

void gpu3d_write(Ds &d, u32 a, u32 v, int size) {
    const u32 o = a & 0xfff;
    if (o >= 0x400 && o < 0x5d0 && geo::held_n.load(std::memory_order_relaxed) >= 256) geo::stalled = true, d.cut = d.long9;
    if (o >= 0x400 && o < 0x440) {  // the FIFO
        if (size == 4) geo::push(v);
        return;
    }
    if (o >= 0x440 && o < 0x5d0) {  // a command's own port
        if (size != 4) return;
        geo::push((u64)(0x100 | ((o - 0x400) >> 2)) << 32 | v);
        return;
    }
    geo::sync();  // (the rest reads or changes what the worker may be using)
    auto set16 = [&](u16 &r, u32 base) {
        if (size == 4) r = (u16)v;
        else if (size == 2) r = (u16)v;
        else r = (o & 1) ? (u16)((r & 0xff) | v << 8) : (u16)((r & 0xff00) | v);
        (void)base;
    };
    if (o == 0x340) g.alpha_ref = v & 31;
    else if (o == 0x350) {
        set16(g.clear_color, 0x350);
        if (size == 4) g.clear_alpha = (v >> 16) & 31;
    } else if (o == 0x352) g.clear_alpha = v & 31;
    else if (o == 0x354) set16(g.clear_depth, 0x354);
    else if (o >= 0x380 && o < 0x3c0) {
        const int i = (o - 0x380) / 2;
        if (size == 4) g.toon[i] = (u16)v, g.toon[i + 1] = (u16)(v >> 16);
        else if (size == 2) g.toon[i] = (u16)v;
    } else if (o >= 0x330 && o < 0x340) {
        const int i = (o - 0x330) / 2;
        if (size == 4) g.edge[i] = (u16)v, g.edge[i + 1] = (u16)(v >> 16);
        else if (size == 2) g.edge[i] = (u16)v;
    } else if (o == 0x358) g.fog_color = (u16)v;
    else if (o == 0x35c) g.fog_offset = (u16)v;
    else if (o >= 0x360 && o < 0x380) {
        for (int k = 0; k < size; k++) g.fog_table[(o - 0x360 + k) & 31] = (u8)(v >> (8 * k)) & 0x7f;
    } else if (o == 0x600 || o == 0x602) {
        if (o == 0x600 && (v & 0x8000)) g.stack_error = false, g.pos_sp = g.pos_sp;
        u32 val = size == 4 ? v : (o == 0x602 ? v << 16 : v);
        if (o == 0x602 || size == 4) {
            d.io9[0x603] = (u8)(val >> 24);
            gpu3d_fifo_irq(d);
        }
    }
}

// The geometry FIFO's interrupt: asked for when it's less than half full, or empty (GXSTAT bits 30-31). Commands are taken at
// once here, so it is always both: the interrupt is on whenever it's asked for, and again once taken (as the hardware's, which
// holds it while the FIFO is so). Games send their commands a piece at a time on it.
void gpu3d_fifo_push(u32 v) { geo::push(v); }
// Words that follow one another in memory: a command whose parameters are all there takes them from there
void gpu3d_fifo_run(const u32 *p, u32 n) {
    const u32 *const end = p + n;
    if (!geo::on.load(std::memory_order_relaxed)) {
        while (p != end && !g.swap_pending) {
            const u32 want = g.ncmds && !g.nparams ? NPARAMS[g.cur & 0xff] : 0;
            if (!want || (u32)(end - p) < want) {
                fifo_word(*p++);
                continue;
            }
            command(g.cur, p);
            p += want, g.cur = 0;
            next_command();
        }
    }
    while (p != end) geo::push(*p++);
}
bool gpu3d_stalled() { return geo::stalled; }
bool gpu3d_fifo_takes() { return geo::held_n.load(std::memory_order_relaxed) < 128; }

void gpu3d_fifo_irq(Ds &d) {
    const int when = d.io9[0x603] >> 6;
    const u32 n = geo::held_n.load(std::memory_order_relaxed);
    if (when && (when == 1 ? n < 128 : n == 0)) raise_irq(d.c9, 21);
}

u32 gpu3d_read(Ds &d, u32 a, int size) {
    geo::sync();
    const u32 o = a & 0xfff;
    if (o == 0x600 || o == 0x602) {
        u32 st = 0;
        if (g.box_result) st |= 2;
        st |= (u32)(g.pos_sp & 31) << 8;
        st |= (u32)(g.proj_sp & 1) << 13;
        if (g.stack_error) st |= 0x8000;
        const u32 n = std::min<u32>(geo::held_n.load(std::memory_order_relaxed), 256);
        st |= n << 16;
        if (n < 128) st |= 1u << 25;  // the FIFO: less than half full, empty
        if (n == 0) st |= 1u << 26;
        if (g.swap_pending) st |= 1u << 27;  // busy
        st |= (u32)(d.io9[0x603] & 0xc0) << 24;
        return o == 0x602 ? st >> 16 : (size == 2 ? st & 0xffff : st);
    }
    if (o == 0x604) return (u32)std::min<size_t>(g.polys.size() - (size_t)g.beyond, 2048) | (u32)std::min<u32>(g.vertex_count, 6144) << 16;
    if (o == 0x606) return std::min<u32>(g.vertex_count, 6144);
    if (o == 0x320) return 46;
    if (o >= 0x620 && o < 0x630) return (u32)g.pos_result[(o - 0x620) / 4];
    if (o >= 0x630 && o < 0x636) return (u16)g.vec_result[(o - 0x630) / 2];
    if (o >= 0x640 && o < 0x680) return (u32)clipm()[(o - 0x640) / 4];
    if (o >= 0x680 && o < 0x6a4) {
        const int k = (o - 0x680) / 4;
        return (u32)g.vec[(k / 3) * 4 + k % 3];
    }
    return 0;
}

// the picture being drawn on another core: waited for before its pixels are read, or before another starts
// (in bands of 8 lines, taken in turn by whoever is free: the other core from the start, the 2D's once its picture is done
// (gpu3d_help), and this one once it needs the picture)
static std::atomic<int> next_band{24}, bands_done{24};
static const Frame3D *volatile banded = nullptr;
static void render_bands() {
    for (int b; (b = next_band.fetch_add(1, std::memory_order_acq_rel)) < 24;) {
        render(*banded, b * 8, b * 8 + 8);
        bands_done.fetch_add(1, std::memory_order_release);
    }
}
static void finish(Ds &d) {
    if (!drawing) return;
    render_bands();
    d.job3d_wait(d.job3d_user), drawing = false;
    while (bands_done.load(std::memory_order_acquire) < 24) {}  // (a band still being drawn by the 2D's core: a short wait)
}
static void render_job(void *) { render_bands(); }

static u32 drawn_serial = 0;  // (the picture in g.fb)
static void start_cpu(Ds &d) {
    Frame3D *f = &snaps[serial & 3];
    drawn_serial = serial;
    if (d.job3d_start) {
        drawing = true;
        banded = f;
        bands_done.store(0, std::memory_order_relaxed);
        next_band.store(0, std::memory_order_release);
        d.job3d_start(d.job3d_user, render_job, f);
    } else {
        render(*f);
    }
}

static void start(Ds &d) {
    finish(d);
    snapshot(d, (u16)(d.io9[0x60] | d.io9[0x61] << 8), g.render_swap & 2);
    g.have_picture = true;
    if (!d.cpu3d && !d.capturing) return;  // (a GPU draws it, from the snapshot: no picture here)
    start_cpu(d);
}

void gpu3d_vblank(Ds &d) {
    geo::sync();
    if (!g.swap_pending) return;
    g.swap_pending = false;
    d.swaps3d++;
    g.render_polys.swap(g.polys);
    g.polys.clear();
    g.vertex_count = 0, g.beyond_was = g.beyond, g.beyond = 0;
    g.around_was = g.around;
    g.flat_too = flat_places.active;
    g.around = {std::max(d.around[0].x, d.around[1].x), std::max(d.around[0].y, d.around[1].y)};
    g.render_swap = g.swap_param;
    g.late = true;
    geo::release();
    if (gpu3d_fifo_takes()) dma_trigger(d.c9, 7);
    gpu3d_fifo_irq(d);
}

// Games copy their textures in the vblank that shows their polygons, and the console draws from line 214 on, when they are there. Drawn at the
// vblank's start, a menu's new frame or a text box had for a moment what was in that memory before
void gpu3d_late(Ds &d) {
    if (!g.late) return;
    g.late = false;
    geo::sync();
    start(d);
}

void gpu3d_render(Ds &d) {
    geo::sync();
    start(d);
}

const u32 *gpu3d_line(Ds &d, int line) {
    finish(d);
    if (!g.have_picture) return nullptr;
    return g.fb + line * 256;
}

const u32 *gpu3d_pixels(Ds &d) {
    finish(d);
    if (!g.have_picture) return nullptr;
    if (drawn_serial != serial) start_cpu(d), finish(d);
    return g.fb;
}

void gpu3d_help() { render_bands(); }

u32 gpu3d_texel(const Frame3D &f, u32 tex, u32 pltt, int s, int t) { return texel(f, tex, pltt, s, t); }

void gpu3d_run_fifo(Ds &) {}

}  // namespace ds
