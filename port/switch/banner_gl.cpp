// The start screen drawn by the GPU on the Switch 2 (banner_dk.h says what and why; banner_dk.cpp is the first Switch's, on deko3d).
// The Switch 2 has no deko3d: its GPU is reached through OpenGL (Mesa's Zink over OunceVK's Vulkan), the same the game's renderer
// uses. A context and a window surface of its own, made before the game's renderer exists and destroyed before it starts; the EGL
// display stays initialized (gl_backend.cpp asks for it again, which is the same one).
//
// The same four functions as banner_dk.cpp, the same shaders (banner_dk_text.h, compiled here by Mesa), the same vertices
// (banner_gpu.h). Drawn at the window's own size into a multisampled image, then copied to the window.
#if defined(__SWITCH2__) && !defined(DKGL)
#include <switch.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <glad/glad.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "rt.h"

#include "banner3d.h"
#include "banner_dk.h"
#include "banner_dk_text.h"
#include "banner_gpu.h"

namespace {
using banner_gpu::MaterialBlock;
using banner_gpu::Vtx;

struct Part {
    u32 first_index = 0, indices = 0;
    MaterialBlock block;
    GLuint tex[3]{};
    u32 sampler[3]{};
    bool opaque = true;
    u32 blend = 0;
};

struct State {
    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    int w = 1280, h = 720;  // the window's size
    GLuint canvas_prog = 0, model_prog = 0, vao_none = 0, vao_model = 0, vbo = 0, ibo = 0, ubo = 0, canvas_tex = 0, fbo = 0, rb_colour = 0, rb_depth = 0;
    GLuint samplers[16]{};
    std::vector<GLuint> textures;
    const banner3d::Model *model = nullptr;
    std::vector<Part> parts;
    std::vector<Vtx> verts;
    std::vector<float> nearness;
    std::vector<size_t> order;
    u32 vertices = 0, frames = 0;
    bool failed = false, canvas_given = false;
    u64 cpu_ticks = 0;
} *g;

GLuint compile(GLenum kind, const char *text) {
    std::string s = text;
    if (s.compare(0, 12, "#version 450") == 0) s[10] = '3';  // (the context is 4.3 at least; nothing in them is newer)
    const GLuint sh = glCreateShader(kind);
    const char *p = s.c_str();
    glShaderSource(sh, 1, &p, nullptr);
    glCompileShader(sh);
    GLint ok = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[600] = "";
        glGetShaderInfoLog(sh, sizeof log, nullptr, log);
        LOG("[banner] a shader of the start screen did not compile: %s\n", log);
        glDeleteShader(sh);
        return 0;
    }
    return sh;
}
GLuint program(const char *vs_text, const char *fs_text) {
    const GLuint vs = compile(GL_VERTEX_SHADER, vs_text), fs = compile(GL_FRAGMENT_SHADER, fs_text);
    if (!vs || !fs) return 0;
    const GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[600] = "";
        glGetProgramInfoLog(p, sizeof log, nullptr, log);
        LOG("[banner] the start screen's shaders did not link: %s\n", log);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

GLenum factor_of(u32 code) {  // the 3DS's blend factors; what is drawn on counts as solid (its alpha 1)
    switch (code) {
    case 0: return GL_ZERO;
    case 2: return GL_SRC_COLOR;
    case 3: return GL_ONE_MINUS_SRC_COLOR;
    case 4: return GL_DST_COLOR;
    case 5: return GL_ONE_MINUS_DST_COLOR;
    case 6: return GL_SRC_ALPHA;
    case 7: return GL_ONE_MINUS_SRC_ALPHA;
    case 9: return GL_ZERO;
    default: return GL_ONE;
    }
}
u32 sampler_of(u8 wrap_u, u8 wrap_v) {  // (the 3DS's wrap modes: 0 clamp, 1 its border, 2 repeat, 3 mirror)
    const auto kind = [](u8 m) { return m == 0 ? 0u : m == 1 ? 3u : m == 3 ? 2u : 1u; };  // (1: its border, which is clear)
    return kind(wrap_u) * 4 + kind(wrap_v);
}

void close_all() {
    if (!g) return;
    if (g->display != EGL_NO_DISPLAY) {
        if (g->context != EGL_NO_CONTEXT && eglGetCurrentContext() == g->context) {
            glFinish();
            // (its objects go with the context)
            eglMakeCurrent(g->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        }
        if (g->surface != EGL_NO_SURFACE) eglDestroySurface(g->display, g->surface);
        if (g->context != EGL_NO_CONTEXT) eglDestroyContext(g->display, g->context);
    }
    delete g;
    g = nullptr;
}
}  // namespace

// For drako3d: the display stays initialized for gl_backend.cpp otherwise, Zink's Vulkan device with it, and drako3d's device made
// after it in the same process didn't get through the game's first seconds (Switch 2, 2026-12-15: the console's error screen;
// started without this screen, it ran)
extern "C" void nx_banner_gl_release() {
    close_all();
    const EGLDisplay d = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (d != EGL_NO_DISPLAY) eglTerminate(d);
    eglReleaseThread();
    LOG("[banner] the EGL display terminated: the GPU is free for drako3d\n");
}

extern "C" bool nx_banner_dk_open(void *native_window) {
    if (g) return true;
    g = new State;
    setenv("MESA_SHADER_CACHE_DIR", "sdmc:/3ds-nx/mesa_cache", 0);  // (as gl_backend.cpp sets them: this screen's shaders are kept there too)
    setenv("MESA_GLSL_CACHE_DIR", "sdmc:/3ds-nx/mesa_cache", 0);
    setenv("NVK_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
    const char *why = nullptr;
    EGLConfig cfg{};
    EGLint n = 0;
    static const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                      EGL_BLUE_SIZE, 8, EGL_NONE};
    static const EGLint ctx_attr[] = {EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_CONTEXT_MAJOR_VERSION_KHR, 4,
                                      EGL_CONTEXT_MINOR_VERSION_KHR, 3, EGL_NONE};
    g->display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g->display == EGL_NO_DISPLAY || !eglInitialize(g->display, nullptr, nullptr)) why = "no EGL display";
    else if (!eglBindAPI(EGL_OPENGL_API)) why = "no desktop OpenGL";
    else if (!eglChooseConfig(g->display, cfg_attr, &cfg, 1, &n) || n < 1) why = "no EGL configuration";
    else if ((g->context = eglCreateContext(g->display, cfg, EGL_NO_CONTEXT, ctx_attr)) == EGL_NO_CONTEXT) why = "no OpenGL 4.3 context";
    else if ((g->surface = eglCreateWindowSurface(g->display, cfg, (EGLNativeWindowType)native_window, nullptr)) == EGL_NO_SURFACE) why = "no window surface";
    else if (!eglMakeCurrent(g->display, g->surface, g->surface, g->context)) why = "the context could not be made current";
    else if (!gladLoadGL()) why = "OpenGL's functions could not be loaded";
    if (!why) {
        eglSwapInterval(g->display, 1);
        EGLint w = 0, h = 0;
        if (eglQuerySurface(g->display, g->surface, EGL_WIDTH, &w) && eglQuerySurface(g->display, g->surface, EGL_HEIGHT, &h) && w > 0 && h > 0)
            g->w = w, g->h = h;
        g->canvas_prog = program(banner_text::canvas_vs, banner_text::canvas_fs);
        g->model_prog = program(banner_text::model_vs, banner_text::model_fs);
        if (!g->canvas_prog || !g->model_prog) why = "its shaders";
    }
    if (why) {
        LOG("[banner] the start screen's GPU drawing could not be set up (%s, EGL %x): it is drawn in software\n", why, (unsigned)eglGetError());
        close_all();
        return false;
    }
    glGenVertexArrays(1, &g->vao_none);
    glGenVertexArrays(1, &g->vao_model);
    glGenBuffers(1, &g->vbo);
    glGenBuffers(1, &g->ibo);
    glGenBuffers(1, &g->ubo);
    glBindBuffer(GL_UNIFORM_BUFFER, g->ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(MaterialBlock), nullptr, GL_DYNAMIC_DRAW);
    glGenTextures(1, &g->canvas_tex);
    glBindTexture(GL_TEXTURE_2D, g->canvas_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1280, 720);
    glGenSamplers(16, g->samplers);
    static const GLenum k_wrap[4] = {GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT, GL_CLAMP_TO_BORDER};
    static const GLfloat k_clear[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; i++) {
        glSamplerParameterfv(g->samplers[i], GL_TEXTURE_BORDER_COLOR, k_clear);
        glSamplerParameteri(g->samplers[i], GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(g->samplers[i], GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(g->samplers[i], GL_TEXTURE_WRAP_S, (GLint)k_wrap[i / 4]);
        glSamplerParameteri(g->samplers[i], GL_TEXTURE_WRAP_T, (GLint)k_wrap[i % 4]);
    }
    // the model's edges smoothed: a multisampled image of the window's size, copied to the window (none: straight to the window)
    glGenFramebuffers(1, &g->fbo);
    glGenRenderbuffers(1, &g->rb_colour);
    glGenRenderbuffers(1, &g->rb_depth);
    glBindRenderbuffer(GL_RENDERBUFFER, g->rb_colour);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, g->w, g->h);
    glBindRenderbuffer(GL_RENDERBUFFER, g->rb_depth);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_DEPTH_COMPONENT24, g->w, g->h);
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, g->rb_colour);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g->rb_depth);
    const bool smooth = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!smooth) {
        glDeleteFramebuffers(1, &g->fbo);
        g->fbo = 0;
    }
    while (glGetError() != GL_NO_ERROR) {
    }
    LOG("[banner] the start screen is drawn by the GPU (%s, %s; %dx%d, %s)\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION),
        g->w, g->h, smooth ? "edges smoothed" : "no smoothing");
    return true;
}

extern "C" bool nx_banner_dk_model(const banner3d::Model *model) {
    if (!g || g->failed) return false;
    g->model = nullptr;
    g->parts.clear();
    if (!model) return true;
    g->textures.assign(model->textures.size(), 0);
    for (size_t i = 0; i < model->textures.size(); i++) {
        const banner3d::Texture &t = model->textures[i];
        if (t.w <= 0 || t.h <= 0 || t.px.size() < (size_t)t.w * t.h) continue;
        glGenTextures(1, &g->textures[i]);
        glBindTexture(GL_TEXTURE_2D, g->textures[i]);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, t.w, t.h);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, t.px.data());
    }
    // one vertex buffer and one index buffer for all its meshes, each mesh's indices counting from the buffer's start
    std::vector<u32> idx;
    u32 v_at = 0;
    for (const banner3d::Mesh &mesh : model->meshes) {
        const banner3d::Material &material = banner_gpu::material_of(*model, mesh);
        Part p;
        p.first_index = (u32)idx.size();
        const u32 count = (u32)mesh.verts.size();
        for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const u32 a = mesh.indices[t], b = mesh.indices[t + 1], c = mesh.indices[t + 2];
            if (a >= count || b >= count || c >= count) continue;
            idx.push_back(v_at + a), idx.push_back(v_at + b), idx.push_back(v_at + c);
        }
        p.indices = (u32)idx.size() - p.first_index;
        v_at += count;
        p.opaque = material.Opaque();
        p.blend = material.blend;
        bool has[3];
        for (int t = 0; t < 3; t++) {
            const int index = material.texture[t];
            has[t] = (material.uses & (8u << t)) != 0 && index >= 0 && (size_t)index < g->textures.size() && g->textures[(size_t)index] != 0;
            p.tex[t] = has[t] ? g->textures[(size_t)index] : g->canvas_tex;
            p.sampler[t] = has[t] ? sampler_of(material.wrap[t][0], material.wrap[t][1]) : 0;
        }
        banner_gpu::fill_block(p.block, material, has);
        g->parts.push_back(p);
    }
    g->vertices = v_at;
    g->verts.resize(std::max<u32>(v_at, 1));
    glBindVertexArray(g->vao_model);
    glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(g->verts.size() * sizeof(Vtx)), nullptr, GL_STREAM_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, g->ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(std::max<size_t>(idx.size(), 1) * 4), idx.empty() ? nullptr : idx.data(), GL_STATIC_DRAW);
    static const int k_count[6] = {3, 4, 4, 4, 4, 2};
    static const size_t k_off[6] = {0, 12, 28, 44, 60, 76};
    for (int i = 0; i < 6; i++) {
        glEnableVertexAttribArray((GLuint)i);
        glVertexAttribPointer((GLuint)i, k_count[i], GL_FLOAT, GL_FALSE, sizeof(Vtx), (const void *)k_off[i]);
    }
    glBindVertexArray(0);
    if (glGetError() != GL_NO_ERROR) {
        LOG("[banner] the banner's textures or meshes were refused by OpenGL\n");
        return false;
    }
    g->model = model;
    LOG("[banner] the banner on the GPU: %zu meshes, %u vertices, %zu triangles, %zu textures\n", model->meshes.size(), v_at, idx.size() / 3,
        model->textures.size());
    return true;
}

extern "C" bool nx_banner_dk_frame(const std::uint32_t *canvas, const banner3d::Frame *frame, int x, int y, int w, int h) {
    if (!g || g->failed) return false;
    const u64 began = armGetSystemTick();
    glBindFramebuffer(GL_FRAMEBUFFER, g->fbo);
    glViewport(0, 0, g->w, g->h);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glClearDepthf(1.0f);
    glClearColor(0.9f, 0.9f, 0.9f, 1.0f);
    glClear(GL_DEPTH_BUFFER_BIT | (g->canvas_given || canvas ? 0 : GL_COLOR_BUFFER_BIT));

    // the screen's picture, over all of it
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g->canvas_tex);
    if (canvas) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1280, 720, GL_RGBA, GL_UNSIGNED_BYTE, canvas);
        g->canvas_given = true;
    }
    if (g->canvas_given) {
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glUseProgram(g->canvas_prog);
        glBindSampler(0, g->samplers[0]);
        glBindVertexArray(g->vao_none);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

    const banner3d::Model *model = g->model;
    if (model && frame && g->canvas_given && g->parts.size() == model->meshes.size() &&
        banner_gpu::fill_vertices(*model, *frame, w, h, g->verts.data(), g->nearness)) {
        // (the banner's place is given on a screen of 1280x720, its first row at the top; OpenGL's window starts at the bottom)
        const float sx = (float)g->w / 1280.0f, sy = (float)g->h / 720.0f;
        const int vx = (int)((float)x * sx + 0.5f), vy = (int)((float)(720 - y - h) * sy + 0.5f);
        const int vw = (int)((float)w * sx + 0.5f), vh = (int)((float)h * sy + 0.5f);
        glViewport(vx, vy, vw, vh);
        glEnable(GL_SCISSOR_TEST);
        glScissor(std::max(vx, 0), std::max(vy, 0), vw, vh);
        glUseProgram(g->model_prog);
        glBindVertexArray(g->vao_model);
        glBindBuffer(GL_ARRAY_BUFFER, g->vbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(g->verts.size() * sizeof(Vtx)), g->verts.data(), GL_STREAM_DRAW);
        glBindBufferBase(GL_UNIFORM_BUFFER, 0, g->ubo);
        glEnable(GL_DEPTH_TEST);
        // what blends, from the farthest to the nearest, after all that is solid (as banner3d's own drawing orders them)
        g->order.resize(g->parts.size());
        for (size_t i = 0; i < g->order.size(); i++) g->order[i] = i;
        std::stable_sort(g->order.begin(), g->order.end(), [](size_t a, size_t b) { return g->nearness[a] < g->nearness[b]; });
        for (int pass = 0; pass < 2; pass++) {
            for (size_t oi = 0; oi < g->parts.size(); oi++) {
                const Part &p = g->parts[pass == 0 ? oi : g->order[oi]];
                if (p.opaque != (pass == 0) || !p.indices) continue;
                glDepthMask(p.opaque ? GL_TRUE : GL_FALSE);
                glDepthFunc(p.opaque ? GL_LEQUAL : GL_LESS);
                if (p.opaque) {
                    glDisable(GL_BLEND);
                } else {
                    glEnable(GL_BLEND);
                    const u32 eq = p.blend & 7;
                    glBlendEquation(eq == 1 ? GL_FUNC_SUBTRACT : eq == 2 ? GL_FUNC_REVERSE_SUBTRACT : GL_FUNC_ADD);
                    glBlendFunc(factor_of(p.blend >> 16 & 15), factor_of(p.blend >> 20 & 15));
                }
                glBindBuffer(GL_UNIFORM_BUFFER, g->ubo);
                glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(MaterialBlock), &p.block);
                for (int t = 0; t < 3; t++) {
                    glActiveTexture(GL_TEXTURE0 + (GLenum)t);
                    glBindTexture(GL_TEXTURE_2D, p.tex[t]);
                    glBindSampler((GLuint)t, g->samplers[p.sampler[t]]);
                }
                glDrawElements(GL_TRIANGLES, (GLsizei)p.indices, GL_UNSIGNED_INT, (const void *)((size_t)p.first_index * 4));
            }
        }
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
        glActiveTexture(GL_TEXTURE0);
    }
    glBindVertexArray(0);
    if (g->fbo) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g->fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, g->w, g->h, 0, 0, g->w, g->h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    if (g->frames < 4) {  // (a mistake of this file's shows in its first frames)
        const GLenum e = glGetError();
        if (e != GL_NO_ERROR) {
            LOG("[banner] OpenGL refused something in the start screen's frame %u (error %x): it goes on in software\n", g->frames, (unsigned)e);
            g->failed = true;
            return false;
        }
    }
    g->cpu_ticks += armGetSystemTick() - began;
    if (!eglSwapBuffers(g->display, g->surface)) {
        LOG("[banner] the start screen's frame could not be shown (EGL %x): it goes on in software\n", (unsigned)eglGetError());
        g->failed = true;
        return false;
    }
    g->frames++;
    return true;
}

extern "C" void nx_banner_dk_close() {
    if (!g) return;
    LOG("[banner] the GPU drew %u frames of the start screen, %u us of this thread each%s\n", g->frames,
        g->frames ? (unsigned)(armTicksToNs(g->cpu_ticks / g->frames) / 1000) : 0u, g->failed ? "; it stopped at an error" : "");
    close_all();
}
#endif  // __SWITCH2__
