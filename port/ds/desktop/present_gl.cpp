// The DS's screens put in the picture by a PC's GPU, and its 3D drawn again larger: present_dk.h's functions over OpenGL 4.3, with the
// consoles' own shaders (shaders/*.glsl, put in ds_shaders.h by tools/pc/build_pc.py). OpenGL's conventions are the other way up: a
// texture's first row is what is drawn at the bottom, so the 3D is drawn upside down for its first row to be the top one.
#include "../switch/present_dk.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <glad/glad.h>

#include <algorithm>
#include <chrono>
#include <stdio.h>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../../switch/output_size.h"
#include "../../filters/filters.h"
#include "../draw3d.h"
#include "../switch/filter_text.h"
#include "../switch/quads.h"
#include "ds_shaders.h"
#include "platform.h"

namespace dsdk {
namespace {

constexpr u32 k_sw = 256, k_sh = 192, k_w = 1280, k_h = 720;
constexpr u32 k_cache = 1024;           // textures kept decoded, from picture to picture
constexpr u32 k_most = ds::k_polys * 8 * 3;    // the polygons' corners, as triangles
constexpr double k_rate = 33513982.0 / (355 * 6 * 263);  // the DS's pictures a second (59.8261)
using Clock = std::chrono::steady_clock;

struct Kept { GLuint tex; u32 w, h, last; u64 look; };
struct Player {  // a DS's pictures (the second's from the first time there are two)
    GLuint screen[2] = {}, aux[2] = {}, hi = 0, hi_depth = 0, hi_fbo = 0;
    ds::Around hi_around;  // (how far past the screen hi goes)
    u32 scale = 0;
    GLuint whole[2] = {}, small[2][2] = {}, mix[2][2] = {};
    int whole_w[2] = {}, whole_h[2] = {}, small_w[2] = {}, small_h[2] = {}, mix_w[2][2] = {}, mix_h[2][2] = {};
    u32 last_3d[2] = {};  // the picture after the last one with the 3D on each screen (0: none yet)
};
struct State {
    EGLDisplay dpy;
    EGLContext ctx;
    EGLSurface surface;
    bool here = false;  // the context is the presenter's thread's
    Player of[k_players];
    GLuint ov, vao[2], quads, polys, engine, nearest, linear, wraps[9];
    GLuint screens_prog, poly_prog, overlay_prog, small_prog, mix_prog[2], quick_prog;
    // a filter: the screens put together first (whole), and at the DS's size (small: this picture's and the one's before)
    std::vector<GLuint> filter_progs;  // (by its place in the list: 0 not tried, ~0 refused)
    int filter = 0;
    bool refused = false;
    GLuint fbo = 0;
    GLuint back = 0;       // the layout's picture around the screens
    u32 back_version = 0;
    int flip = 0;
    u32 want_scale = 4, ov_version = 0, frames = 0, frames3d = 0;
    int output = 0, w = 0, h = 0;
    Stats stats;
    std::vector<Kept> kept;
    std::unordered_map<u64, u32> by_look;
    std::vector<ds::draw3d::Corner> corners;
    std::vector<ds::draw3d::Run> runs;
    std::vector<u32> texels;
    Clock::time_point next;
    int skipped = 0;  // pictures not shown, one after another, for being late
};
State *g;

GLuint stage(GLenum type, std::string text) {
    text.replace(text.find("450"), 3, "430");
    const GLuint s = glCreateShader(type);
    const GLchar *p = text.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    return s;
}
GLuint program(const std::string &vs, const char *fs) {
    const GLuint p = glCreateProgram(), v = stage(GL_VERTEX_SHADER, vs), f = stage(GL_FRAGMENT_SHADER, fs);
    glAttachShader(p, v), glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v), glDeleteShader(f);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (ok) return p;
    char why[1024] = "";
    glGetProgramInfoLog(p, sizeof why, nullptr, why);
    return fprintf(stderr, "[gl] a program couldn't be made: %s\n", why), 0;
}
GLuint texture(u32 w, u32 h, GLenum format = GL_RGBA8) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
    return t;
}
GLuint sampler(GLenum filter, GLenum s, GLenum t) {
    GLuint n;
    glGenSamplers(1, &n);
    glSamplerParameteri(n, GL_TEXTURE_MIN_FILTER, filter), glSamplerParameteri(n, GL_TEXTURE_MAG_FILTER, filter);
    glSamplerParameteri(n, GL_TEXTURE_WRAP_S, s), glSamplerParameteri(n, GL_TEXTURE_WRAP_T, t);
    return n;
}
void pixels(GLuint t, u32 w, u32 h, const u32 *px) {  // (its first w x h)
    glBindTexture(GL_TEXTURE_2D, t);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px);
}
void use(u32 unit, GLuint t, GLuint s) { glActiveTexture(GL_TEXTURE0 + unit), glBindTexture(GL_TEXTURE_2D, t), glBindSampler(unit, s); }

bool size_3d(Player &p) {
    if (p.hi) glDeleteTextures(1, &p.hi), glDeleteTextures(1, &p.hi_depth);
    else glGenFramebuffers(1, &p.hi_fbo);
    p.scale = g->want_scale;
    const u32 w = p.hi_around.w() * p.scale, h = p.hi_around.h() * p.scale;
    glActiveTexture(GL_TEXTURE0);
    p.hi = texture(w, h), p.hi_depth = texture(w, h, GL_DEPTH_COMPONENT32F);
    glBindFramebuffer(GL_FRAMEBUFFER, p.hi_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, p.hi, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, p.hi_depth, 0);
    fprintf(stderr, "[gl] the 3D drawn at %ux%u\n", w, h);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
}

bool make_player(Player &p) {
    constexpr u32 most_w = k_sw + 2 * ds::k_around_x, most_h = k_sh + 2 * ds::k_around_y;
    glActiveTexture(GL_TEXTURE0);
    for (int i = 0; i < 2; i++) p.screen[i] = texture(most_w, most_h), p.aux[i] = texture(most_w, most_h);
    return size_3d(p);
}

// a polygon's texture (its place in `kept`, from 1; 0: none), decoded once and kept while it looks the same
u32 texture_for(const ds::Frame3D &f, const ds::Poly3D &p, std::unordered_map<u64, u32> &made) {
    ds::draw3d::Texture t;
    if (!ds::draw3d::texture_of(f, p, &t)) return 0;
    auto [it, fresh] = made.try_emplace(t.key, 0);
    if (!fresh) return it->second;
    const u64 look = ds::draw3d::look_of(f, p, t);
    if (auto hit = g->by_look.find(look); hit != g->by_look.end()) return g->kept[hit->second].last = g->frames, it->second = hit->second + 1;
    u32 at = (u32)g->kept.size();
    if (at < k_cache) {
        g->kept.push_back({});
    } else {  // (the one longest unused)
        at = 0;
        for (u32 i = 1; i < k_cache; i++)
            if (g->kept[i].last < g->kept[at].last) at = i;
        if (g->kept[at].last == g->frames) return 0;
        g->by_look.erase(g->kept[at].look);
    }
    Kept &k = g->kept[at];
    if (k.w != t.w || k.h != t.h) {
        if (k.tex) glDeleteTextures(1, &k.tex);
        k.tex = texture(k.w = t.w, k.h = t.h);
    }
    k.look = look, k.last = g->frames;
    g->by_look[look] = at;
    g->texels.resize(t.w * t.h);
    ds::draw3d::decode(f, p, t.w, t.h, g->texels.data());
    pixels(k.tex, t.w, t.h, g->texels.data());
    return it->second = at + 1;
}

// the 3D picture drawn again, larger, into the DS's hi
void draw_3d(const Player &p, const ds::Frame3D &f) {
    glActiveTexture(GL_TEXTURE0);
    std::unordered_map<u64, u32> made;
    g->runs.clear();
    const u32 n = ds::draw3d::corners(f, g->corners.data(), k_most, g->runs, [&](const ds::Poly3D &p) { return texture_for(f, p, made); });
    float block[132], color[4], depth;
    ds::draw3d::engine_block(f, block);
    ds::draw3d::clear_of(f, color, &depth);
    glBindBuffer(GL_UNIFORM_BUFFER, g->engine);
    glBufferData(GL_UNIFORM_BUFFER, sizeof block, block, GL_STREAM_DRAW);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, g->engine);
    glBindBuffer(GL_ARRAY_BUFFER, g->polys);
    glBufferData(GL_ARRAY_BUFFER, n * sizeof(ds::draw3d::Corner), g->corners.data(), GL_STREAM_DRAW);
    glBindFramebuffer(GL_FRAMEBUFFER, p.hi_fbo);
    glViewport(0, 0, p.hi_around.w() * p.scale, p.hi_around.h() * p.scale);
    glDepthMask(GL_TRUE);
    glClearBufferfv(GL_COLOR, 0, color);
    glClearBufferfv(GL_DEPTH, 0, &depth);
    glEnable(GL_DEPTH_TEST);
    glUseProgram(g->poly_prog);
    glBindVertexArray(g->vao[1]);
    for (const ds::draw3d::Run &r : g->runs) {
        if (!r.count) continue;
        glDepthMask(r.write_depth);
        glDepthFunc(r.equal ? GL_LEQUAL : GL_LESS);
        r.translucent && (f.disp3d & 8) ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
        use(0, r.tex ? g->kept[r.tex - 1].tex : 0, g->wraps[r.wrap]);
        glDrawArrays(GL_TRIANGLES, r.first, r.count);
    }
    glDisable(GL_DEPTH_TEST);
}

bool make_all() {
    // clip z from the consoles' 0 to 1 to OpenGL's -1 to 1, and y the other way up
    std::string pv = ds_poly_vsh;
    const std::string was = "gl_Position = aPos;";
    pv.replace(pv.find(was), was.size(), "gl_Position = vec4(aPos.x, -aPos.y, aPos.z * 2.0 - aPos.w, aPos.w);");
    g->screens_prog = program(ds_screen_vsh, ds_screen_fsh), g->poly_prog = program(pv, ds_poly_fsh), g->overlay_prog = program(ds_screen_vsh, ds_overlay_fsh);
    g->small_prog = program(ds_screen_vsh, ds_small_fsh);
    g->mix_prog[0] = program(ds_screen_vsh, ds_mix_a_fsh), g->mix_prog[1] = program(ds_screen_vsh, ds_mix_b_fsh), g->quick_prog = program(ds_screen_vsh, ds_quick_fsh);
    if (!g->screens_prog || !g->poly_prog || !g->overlay_prog || !g->small_prog || !g->mix_prog[0] || !g->mix_prog[1] || !g->quick_prog) return false;
    g->ov = texture(k_w, k_h);
    g->nearest = sampler(GL_NEAREST, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE), g->linear = sampler(GL_LINEAR, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE);
    static const GLenum k_wrap[3] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT};
    for (int i = 0; i < 9; i++) g->wraps[i] = sampler(GL_NEAREST, k_wrap[i / 3], k_wrap[i % 3]);
    glGenFramebuffers(1, &g->fbo);
    glGenVertexArrays(2, g->vao);
    glGenBuffers(1, &g->quads), glGenBuffers(1, &g->polys), glGenBuffers(1, &g->engine);
    glBindVertexArray(g->vao[0]);
    glBindBuffer(GL_ARRAY_BUFFER, g->quads);
    for (int i = 0; i < 4; i++) glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(Vtx), (void *)(size_t)(i * 16)), glEnableVertexAttribArray(i);
    glBindVertexArray(g->vao[1]);
    glBindBuffer(GL_ARRAY_BUFFER, g->polys);
    for (int i = 0; i < 3; i++) glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(ds::draw3d::Corner), (void *)(size_t)(i * 16)), glEnableVertexAttribArray(i);
    g->corners.resize(k_most);
    glDisable(GL_CULL_FACE), glDisable(GL_SCISSOR_TEST);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    return make_player(g->of[0]);
}
}  // namespace

bool open(NWindow *, int output_lines) {
    if (g) return true;
    g = new State();
    g->output = output_lines;
    output::size(output_lines, &g->w, &g->h);
    desktop::open_window();
    desktop::surface_size(g->w, g->h);
    g->dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLConfig cfg;
    EGLint n = 0;
    const EGLint attr[] = {EGL_CONTEXT_MAJOR_VERSION_KHR, 4, EGL_CONTEXT_MINOR_VERSION_KHR, 3, EGL_NONE};
    bool ok = g->dpy && eglInitialize(g->dpy, nullptr, nullptr) && eglChooseConfig(g->dpy, nullptr, &cfg, 1, &n) &&
              (g->ctx = eglCreateContext(g->dpy, cfg, EGL_NO_CONTEXT, attr)) != EGL_NO_CONTEXT &&
              (g->surface = eglCreateWindowSurface(g->dpy, cfg, nullptr, nullptr)) != EGL_NO_SURFACE &&
              eglMakeCurrent(g->dpy, g->surface, g->surface, g->ctx) && gladLoadGL();
    if (ok) eglSwapInterval(g->dpy, 0);  // (the pace is kept in frame(): the display's may be another)
    ok = ok && make_all();
    if (ok) fprintf(stderr, "[gl] %s; the picture is %dx%d\n", (const char *)glGetString(GL_RENDERER), g->w, g->h);
    else fprintf(stderr, "[gl] the GPU couldn't be set up (%x): the CPU scales the screens\n", eglGetError());
    if (g->ctx) eglMakeCurrent(g->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);  // (the presenter's thread takes it)
    if (!ok) close();
    return ok;
}

namespace {
// the filter chosen, compiled the first time (0: none, or a plain one)
GLuint filter_program() {
    const std::vector<filters::Filter> &l = filters::list();
    if (g->filter < filters::PLAIN || g->filter >= (int)l.size()) return 0;
    if (g->filter_progs.size() < l.size()) g->filter_progs.resize(l.size());
    GLuint &p = g->filter_progs[(size_t)g->filter];
    if (!p) {
        const filters::Filter &f = l[(size_t)g->filter];
        const auto t0 = Clock::now();
        p = program(ds_screen_vsh, (ds_filter_head + f.text + (f.keeps_3d ? ds_filter_tail_3d : ds_filter_tail)).c_str());
        fprintf(stderr, "[filter] %s: %s in %.2f s\n", f.file.c_str(), p ? "compiled" : "NOT compiled", std::chrono::duration<double>(Clock::now() - t0).count());
        if (!p) p = ~0u;
    }
    g->refused = p == ~0u;
    return p == ~0u ? 0 : p;
}
// a picture of this size to draw into (made again when its size isn't that)
void draw_into(GLuint &t, int &tw, int &th, int w, int h) {
    if (tw != w || th != h) {
        if (t) glDeleteTextures(1, &t);
        glActiveTexture(GL_TEXTURE0);
        t = texture(tw = w, th = h);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
    glViewport(0, 0, w, h);
}
}  // namespace

bool frame(const Screens *players, int n, const Quad *quads, int count, const u32 *overlay, u32 overlay_version) {
    if (!g) return false;
    if (!g->here) {
        if (!eglMakeCurrent(g->dpy, g->surface, g->surface, g->ctx)) return false;
        g->here = true, g->next = Clock::now();
    }
    const auto t0 = Clock::now();
    const auto period = std::chrono::nanoseconds((long long)(1e9 / k_rate));
    // a picture already late isn't shown: with a display slow to take them (a second game on the same PC, a window out of sight) the
    // game goes on at its own speed, and what is lost is a picture, not time or sound
    if (t0 > g->next + period + period / 2 && g->skipped < 4) return g->skipped++, g->next += period, true;
    g->skipped = 0;
    int w, h;
    output::size(g->output, &w, &h);
    if (w != g->w || h != g->h) desktop::surface_size(g->w = w, g->h = h);
    n = std::clamp(n, 1, k_players);
    bool hi[k_players] = {};
    for (int p = 0; p < n; p++) {
        Player &pl = g->of[p];
        const ds::Frame3D *f3d = players[p].f3d;
        const bool some = f3d && ds::draw3d::any(*f3d);
        hi[p] = some && players[p].aux[0];
        if (some && (f3d->around.x != pl.hi_around.x || f3d->around.y != pl.hi_around.y)) pl.hi_around = f3d->around, pl.scale = 0;
        if (!pl.screen[0] ? !make_player(pl) : g->want_scale != pl.scale && !size_3d(pl)) return false;
    }

    // the screens' pixels, and with a 3D picture, how it takes part in them (aux)
    glActiveTexture(GL_TEXTURE0);
    bool used[k_players][2] = {};
    const auto whose = [&](const Quad &q) { return std::min(q.screen >> 1, n - 1); };
    for (int i = 0; i < count; i++) used[whose(quads[i])][quads[i].screen & 1] = true;
    for (int k = 0; k < 2 * n; k++) {
        const int p = k >> 1, s = k & 1;
        const Screens &of = players[p];
        if (!used[p][s]) continue;
        pixels(g->of[p].screen[s], of.around[s].w(), of.around[s].h(), of.px[s]);
        if (of.aux[s] && of.f3d) pixels(g->of[p].aux[s], of.around[s].w(), of.around[s].h(), of.aux[s]);
    }
    const Screens &screens = players[0];
    if (overlay && overlay_version != g->ov_version) pixels(g->ov, k_w, k_h, overlay), g->ov_version = overlay_version;
    if (screens.picture && screens.picture_version != g->back_version) {
        if (!g->back) g->back = texture(k_w, k_h);
        pixels(g->back, k_w, k_h, screens.picture), g->back_version = screens.picture_version;
    }
    const GLuint filter = filter_program();
    const int plain = g->filter < filters::PLAIN ? g->filter : 0;
    bool with_3d[k_players][2] = {};
    int large[k_players][2] = {};  // (a screen with none of the 3D is put together at the DS's size)
    for (int k = 0; k < 2 * n && filter; k++) {
        const int p = k >> 1, s = k & 1;
        Player &pl = g->of[p];
        if (hi[p] && used[p][s] && has_3d(players[p].px[s], players[p].around[s])) pl.last_3d[s] = g->frames + 1;
        with_3d[p][s] = hi[p] && pl.last_3d[s] && g->frames - pl.last_3d[s] + 1 < 120;
        large[p][s] = with_3d[p][s] ? (int)pl.scale : 1;
    }
    for (int p = 0; p < n; p++)
        if (hi[p]) draw_3d(g->of[p], *players[p].f3d), g->frames3d++, g->stats.polys += players[p].f3d->npolys;

    // the quads (a strip each: top left, top right, bottom left, bottom right), and the overlay's, the whole picture
    std::vector<Vtx> vt;
    vt.resize((size_t)(count + 1 + 2 * n) * 4);
    for (int i = 0; i < count; i++) {
        const int p = whose(quads[i]), s = quads[i].screen & 1;
        quad_corners(quads[i], players[p].around[s], g->of[p].hi_around, hi[p], large[p][s], plain, (float)g->h, g->frames, &vt[(size_t)i * 4]);
        if (!filter) in_texture(&vt[(size_t)i * 4], (float)(k_sw + 2 * ds::k_around_x), (float)(k_sh + 2 * ds::k_around_y));
    }
    for (int k = 0; k < 4; k++) vt[(size_t)count * 4 + k] = {{(k & 1) * 2 - 1.0f, 1.0f - (k >> 1) * 2, (float)(k & 1), (float)(k >> 1)}, {}, {1}, {}};
    for (int k = 0; k < 2 * n; k++) whole_corners(players[k >> 1].around[k & 1], g->of[k >> 1].hi_around, hi[k >> 1] && with_3d[k >> 1][k & 1], false, &vt[(size_t)(count + 1 + k) * 4]);
    glBindBuffer(GL_ARRAY_BUFFER, g->quads);
    glBufferData(GL_ARRAY_BUFFER, vt.size() * sizeof(Vtx), vt.data(), GL_STREAM_DRAW);
    if (filter) {  // the screens put together, larger if the 3D is, and at the DS's size
        glDisable(GL_BLEND);
        glBindVertexArray(g->vao[0]);
        g->flip ^= 1;
        for (int k = 0; k < 2 * n; k++) {
            const int p = k >> 1, s = k & 1;
            if (!used[p][s]) continue;
            Player &pl = g->of[p];
            const int w = players[p].around[s].w(), h = players[p].around[s].h();
            use(1, pl.hi, g->linear), use(2, pl.aux[s], g->nearest);
            draw_into(pl.whole[s], pl.whole_w[s], pl.whole_h[s], w * large[p][s], h * large[p][s]);
            glUseProgram(g->screens_prog);
            use(0, pl.screen[s], g->nearest);
            glDrawArrays(GL_TRIANGLE_STRIP, (count + 1 + k) * 4, 4);
            if (pl.small_w[s] != w || pl.small_h[s] != h)
                for (GLuint &t : pl.small[s]) pl.small_w[s] = 0, draw_into(t, pl.small_w[s], pl.small_h[s], w, h);
            draw_into(pl.small[s][g->flip], pl.small_w[s], pl.small_h[s], w, h);
            glUseProgram(g->small_prog);
            use(0, pl.whole[s], g->linear);
            glDrawArrays(GL_TRIANGLE_STRIP, (count + 1 + k) * 4, 4);
        }
    }
    if (!filter) {  // how the 3D takes part in the screens' pixels, for quick_fsh.glsl
        glDisable(GL_BLEND);
        glBindVertexArray(g->vao[0]);
        for (int k = 0; k < 2 * n; k++) {
            const int p = k >> 1, s = k & 1;
            Player &pl = g->of[p];
            for (int m = 0; m < 2 && used[p][s] && hi[p]; m++) {
                draw_into(pl.mix[s][m], pl.mix_w[s][m], pl.mix_h[s][m], k_sw + 2 * ds::k_around_x, k_sh + 2 * ds::k_around_y);
                glViewport(0, 0, players[p].around[s].w(), players[p].around[s].h());
                glUseProgram(g->mix_prog[m]);
                use(0, pl.screen[s], g->nearest), use(2, pl.aux[s], g->nearest);
                glDrawArrays(GL_TRIANGLE_STRIP, (count + 1 + k) * 4, 4);
            }
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, g->w, g->h);
    static const float black[4] = {0, 0, 0, 1};
    glClearBufferfv(GL_COLOR, 0, black);
    glEnable(GL_BLEND);
    glBindVertexArray(g->vao[0]);
    const auto whole_picture = [&](GLuint t, GLuint how) {
        glUseProgram(g->overlay_prog);
        use(0, t, how);
        glDrawArrays(GL_TRIANGLE_STRIP, count * 4, 4);
    };
    if (screens.picture && !screens.picture_front) whole_picture(g->back, g->linear);
    glUseProgram(filter ? filter : g->quick_prog);
    for (int i = 0; i < count; i++) {
        const int s = quads[i].screen & 1;
        const Player &pl = g->of[whose(quads[i])];
        if (filter) use(0, pl.whole[s], g->linear), use(1, pl.small[s][g->flip], g->linear), use(2, pl.small[s][g->flip ^ 1], g->linear);
        else use(0, pl.screen[s], g->linear), use(1, pl.hi, g->linear), use(2, pl.mix[s][0], g->linear), use(3, pl.mix[s][1], g->linear);
        glDrawArrays(GL_TRIANGLE_STRIP, i * 4, 4);
    }
    if (screens.picture && screens.picture_front) whole_picture(g->back, g->linear);
    if (overlay) whole_picture(g->ov, g->nearest);
    g->stats.cpu_ns += std::chrono::nanoseconds(Clock::now() - t0).count(), g->stats.frames++, g->frames++;

    // its turn: the DS's own pace, whatever the display's (a picture that comes late doesn't make the ones after it wait more)
    g->next = std::max(g->next + period, Clock::now() - period);
    if (const auto left = g->next - Clock::now(); left > std::chrono::milliseconds(2)) std::this_thread::sleep_for(left - std::chrono::milliseconds(2));
    while (Clock::now() < g->next) std::this_thread::yield();
    return eglSwapBuffers(g->dpy, g->surface);
}

void set_scale(u32 s) {
    if (g) g->want_scale = std::clamp<u32>(s, 1, 6);
}
u32 scale() { return g ? g->of[0].scale : 0; }
void set_filter(int at) {
    if (g) g->filter = at, g->refused = false;
}
bool filter_refused() { return g && g->refused; }
void set_output(int lines) {
    if (g) g->output = lines;
}
bool measured(float &, float &) { return false; }
void capture(int) {}  // (a PC doesn't share its screens yet)
bool captured(const u32 **, int *, int *, int *) { return false; }
Stats take_stats() {
    Stats s;
    if (g) std::swap(s, g->stats);
    return s;
}
void close() {
    if (!g) return;
    fprintf(stderr, "[gl] %u pictures shown, %u with the 3D drawn larger; %zu textures kept\n", g->frames, g->frames3d, g->kept.size());
    if (g->ctx) eglDestroyContext(g->dpy, g->ctx);  // (its thread has ended, and what is in it goes with it)
    if (g->surface) eglDestroySurface(g->dpy, g->surface);
    delete g, g = nullptr;
}

}  // namespace dsdk
