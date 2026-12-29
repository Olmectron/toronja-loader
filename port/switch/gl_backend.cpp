// The PICA200's rasterization and fragment pipeline on the Switch's GPU, through OpenGL (Mesa's nouveau driver, switch-mesa).
//
// This is the runtime's "metal_*" backend interface (gpu/pica.h), the one upstream's Metal renderer implements: the CPU still runs the
// vertex programs (vertex.cpp, with NEON) and hands over batches of shaded triangles (MBatch), and the GPU clips, rasterizes, textures,
// combines (TEV), lights, fogs, tests and blends them. That last part was most of a core's work in the software rasterizer.
//
// Fragment shaders are port/wiiu/shadergen.cpp's GLSL, one per fragment state, compiled by Mesa the first time a state is met. The vertex
// shader is its pass-through one. Three things differ from GX2 and are changed in the text: GL's window has y up, as the PICA's has (GX2's
// goes down, so the Wii U's vertex shader negates y); GL's clip depth is -w..w, not 0..w; and GL's uniform block bindings are shared by
// the stages, so the fragment shader's block moves to binding 1.
//
// Render targets live in GL textures. Guest memory and the texture are kept in step the way metal.mm does it: a target is "synced" when
// the texture holds what guest memory holds, or newer ("gpu_newer"); the runtime asks for a write-back before the CPU reads memory a
// target covers (metal_guest_read: display transfers, render-to-texture, cache invalidations) and says when the CPU wrote it
// (metal_guest_written), definitely (a fill, a transfer) or maybe (a cache flush: counted only if the bytes changed, by their hash).
//
// Everything here runs on the GPU thread (gsp_process_gx), which owns the GL context; it is made when the first batch comes.
#include <switch.h>

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <glad/glad.h>

#include <pthread.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_set>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "fps60_blend.h"
#include "gpu/pica.h"
#include "gpu/texpack.h"
#include "loader.h"
#include "services/services.h"
#include "shadergen.h"
#include "trace.h"
#include "output_size.h"
#ifdef TORONJA_DESKTOP
#include "../desktop/platform.h"
#endif
#include "shader_text.h"
#include "leave_switch.h"
#include "share_switch.h"
#include "vertex_arrays.h"

bool switch_gl_enabled();  // frontend_switch.cpp: renderer = gl (the default) or soft in switch.txt
bool switch_async_shaders();  // async_shaders = 1 (the default): a draw whose program is being made is left out, not waited for
int switch_uber_mode();   // uber = 1: a fragment state with no shader yet draws with the uber shader (0: its own is compiled on the spot)
int switch_preload_mode(); // preload = 1: the last sessions' shaders are made while the game already runs (0: before it starts, behind a bar)
int switch_vsync();        // vsync = 1: eglSwapBuffers waits for the display (0: it doesn't; presenting is paced by the VBlank timer either way)
int switch_gpu_vs_mode();  // gpu_vs = 0: vertex programs on the CPU, 1: on the GPU, 2: on the GPU, each checked against the CPU once
void switch_busy_window(u32 *render_pct, u32 *guest_pct);  // frontend_switch.cpp: how busy the GPU thread and the guest were since the last call

namespace prof {
void register_current(const char *name);  // prof_switch.cpp
}
// the texture pack's thread (runtime/gpu/texpack.cpp: walking its folder, decoding PNGs): the lowest priority, on the cores of VBlank and the
// game's code, so it only takes what they leave
void texpack_thread_started() {
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 0, 3);
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3F);
}
bool switch_profiling();  // frontend_switch.cpp: profile = 1
namespace gpu {
static bool pipe_valid;  // bind_pipeline's record is what GL has
bool raster_batch_nonempty();  // raster.cpp: triangles or vertex jobs wait in the batch
u64 shipped_set_id;  // (shadergen.h; the Wii U's compiled shader set: none here)

namespace {
bool active;     // the backend takes the batches (metal_init)
bool gl_ready;   // the context is made (on the GPU thread)
bool gl_failed;  // it couldn't be: draws are dropped, and the log says why
EGLDisplay egl_display = EGL_NO_DISPLAY;
EGLContext egl_context = EGL_NO_CONTEXT;
EGLSurface egl_surface = EGL_NO_SURFACE;
EGLConfig egl_cfg;
EGLint egl_ctx_attr[12];
bool gl45;  // GL 4.5 or later: the shaders' #version 450 stands

GLuint vao, vbo, ibo, ubo;
GLint ubo_align = 256;

// ---------------------------------------------------------------- context
// gpu_vs = 2: Mesa's own words for every GL error (KHR_debug, a debug context), to the log
void APIENTRY gl_debug(GLenum source, GLenum type, GLuint id, GLenum severity, GLsizei, const GLchar *message, const void *) {
    static u32 n;
    if (severity == GL_DEBUG_SEVERITY_NOTIFICATION || ++n > 80) return;
    LOG("[gl debug] type %x severity %x id %u: %s\n", type, severity, id, message);
}

void ring_init();  // below

void output_first();  // below: the window's size

bool make_context() {
    mkdir(CARD "/3ds-nx/mesa_cache", 0777);  // Mesa's own shader cache, if this build of it has one
    setenv("MESA_SHADER_CACHE_DIR", CARD "/3ds-nx/mesa_cache", 0);
    setenv("MESA_GLSL_CACHE_DIR", CARD "/3ds-nx/mesa_cache", 0);
    // (--backend zink: OpenGL over NXVK's Vulkan driver, which refuses its device without this; nothing to switch-mesa's nouveau)
    setenv("NVK_I_WANT_A_BROKEN_VULKAN_DRIVER", "1", 0);
    output_first();
    egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (egl_display == EGL_NO_DISPLAY || !eglInitialize(egl_display, nullptr, nullptr)) {
        LOG("[gl] no EGL display (%x)\n", eglGetError());
        return false;
    }
    if (!eglBindAPI(EGL_OPENGL_API)) {
        LOG("[gl] no desktop OpenGL (%x)\n", eglGetError());
        return false;
    }
    LOG("[gl] EGL %s; extensions: %s\n", eglQueryString(egl_display, EGL_VERSION), eglQueryString(egl_display, EGL_EXTENSIONS));
    // A window configuration that renders desktop GL (asking for EGL_PBUFFER_BIT found none at all on a console, 2026-11-21)
    static const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
                                      EGL_BLUE_SIZE, 8, EGL_NONE};
    EGLConfig cfg;
    EGLint n = 0;
    if (!eglChooseConfig(egl_display, cfg_attr, &cfg, 1, &n) || n < 1) {
        LOG("[gl] no EGL config (%x, %d found)\n", eglGetError(), n);
        return false;
    }
    // 4.3 core at least: explicit bindings and std140 blocks in the shaders
    const bool debug = switch_gpu_vs_mode() == 2;
    const EGLint ctx_attr[] = {EGL_CONTEXT_OPENGL_PROFILE_MASK_KHR, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT_KHR, EGL_CONTEXT_MAJOR_VERSION_KHR, 4,
                               EGL_CONTEXT_MINOR_VERSION_KHR, 3, EGL_CONTEXT_FLAGS_KHR, debug ? EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR : 0, EGL_NONE};
    egl_cfg = cfg;
    memcpy(egl_ctx_attr, ctx_attr, sizeof ctx_attr);
    egl_context = eglCreateContext(egl_display, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (egl_context == EGL_NO_CONTEXT) {
        LOG("[gl] no GL 4.3 core context (%x)\n", eglGetError());
        return false;
    }
    // The window is this context's: the screens are drawn from the GPU's own images (gl_present), with no copy back to guest memory. With
    // the software renderer the frontend has the window instead, through libnx's framebuffer.
    egl_surface = eglCreateWindowSurface(egl_display, cfg, (EGLNativeWindowType)nwindowGetDefault(), nullptr);
    if (egl_surface == EGL_NO_SURFACE) {
        LOG("[gl] no window surface (%x)\n", eglGetError());
        return false;
    }
    if (!eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context)) {
        LOG("[gl] can't make the context current (%x)\n", eglGetError());
        return false;
    }
    // No waiting for the display in eglSwapBuffers (unless vsync = 1 in switch.txt): the frontend presents once a VBlank of the 3DS's at
    // most, by its own timer, and while this thread waited here it drew nothing. game K game K, a 60 fps game: 1.1 s of every 10
    // in that wait, at 15-20 fps (log, 2026-11-22). Horizon's compositor shows whole buffers, so there's no tearing to trade for it.
    eglSwapInterval(egl_display, switch_vsync() ? 1 : 0);
    if (!gladLoadGL()) {
        LOG("[gl] glad couldn't load GL\n");
        return false;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    gl45 = major > 4 || (major == 4 && minor >= 5);
    if (debug && glDebugMessageCallback) {
        glEnable(GL_DEBUG_OUTPUT);
        glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);  // in the call that caused it, so the log's order is the calls'
        glDebugMessageCallback(gl_debug, nullptr);
        LOG("[gl] debug output on (gpu_vs = 2)\n");
    }
    LOG("[gl] %s, %s, GL %d.%d\n", (const char *)glGetString(GL_RENDERER), (const char *)glGetString(GL_VERSION), major, minor);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &ubo_align);
    if (ubo_align < 16) ubo_align = 16;

    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ibo);
    glGenBuffers(1, &ubo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ibo);
    // OutVertex (pica.h): position, quaternion, colour, tc0, tc1 | tc2 at 22, view at 18, tc0.w at 16, as the pass-through shader reads them
    static const u32 offs[7] = {0, 4 * 4, 8 * 4, 12 * 4, 22 * 4, 18 * 4, 16 * 4};
    for (u32 i = 0; i < 7; i++) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(OutVertex), (const void *)(uintptr_t)offs[i]);
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    ring_init();
    return true;
}

// The context is made at start-up (metal_init, on the main thread), so a GPU that can't start leaves the software renderer in charge
// instead of a black screen; the GPU thread takes it over at its first batch.
void precompile_from_card();  // below: the stages the last sessions made, at the GPU thread's first GL work
void make_uber_shaders();
void warm_all();
void async_start();
void shader_wait_started();   // below: the method in the log, and its counts from here
u32 init_scale();             // below: the internal resolution, for handheld or docked play
extern int dyn_mode;          // below: the dynamic resolution
bool ensure_gl() {
    if (gl_ready) return true;
    if (gl_failed) return false;
    if (!eglMakeCurrent(egl_display, egl_surface, egl_surface, egl_context)) {
        gl_failed = true;
        LOG("[gl] the GPU thread can't take the context (%x): nothing will be drawn. Put  renderer = soft  in sdmc:/3ds-nx/switch.txt\n", eglGetError());
        return false;
    }
    gl_ready = true;
    prof::register_current("gpu");  // (always: the in-game menu can start the profiler later)
    LOG("[gl] the GPU thread has the context\n");
    const u32 s0 = init_scale();
    LOG("[gl] internal resolution %ux (%s)\n", s0, appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
    LOG("[gl] dynamic resolution: %s\n", dyn_mode ? "on" : "off");
    precompile_from_card();
    make_uber_shaders();
#ifdef TORONJA_DESKTOP
    warm_all();
#endif
    async_start();
    shader_wait_started();
    return true;
}

// ---------------------------------------------------------------- the stream ring
// Vertices, indices and uniform blocks go into one persistently mapped, coherent buffer (ARB_buffer_storage), a memcpy each, and the
// draws point into it, instead of a glBufferData a buffer a draw: on this same Mesa, SwitchWakerHD (a Wii U recompilation) measured that
// as one of its largest costs per draw (docs/switch-port.md there). Four segments with a fence each: the GPU is done with a segment before
// it's written again. Without the extension, or for something bigger than a segment, each upload is a glBufferData as before.
typedef void(APIENTRYP PFN_glBufferStorage)(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags);
constexpr GLbitfield k_MAP_PERSISTENT = 0x0040, k_MAP_COHERENT = 0x0080;
struct StreamRing {
    GLuint buf = 0;
    u8 *ptr = nullptr;
    u32 at = 0, seg = 0;
    GLsync fence[4] = {};
    static constexpr u32 SEG = 8u << 20, SIZE = 4 * SEG;
} ring;
u32 ring_epoch;  // segments begun: an upload's bytes stay where they are until the ring comes round to its segment again
u32 ring_waits;  // for the log: times the GPU wasn't done with a segment yet
u64 ring_wait_ns;  // and how long it waited

void ring_init() {
    const char *ext = nullptr;
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; i++)
        if (!strcmp((const char *)glGetStringi(GL_EXTENSIONS, i), "GL_ARB_buffer_storage")) ext = "yes";
    auto storage = (PFN_glBufferStorage)eglGetProcAddress("glBufferStorage");
    if (!ext || !storage) {
        LOG("[gl] no ARB_buffer_storage: uploads stay glBufferData\n");
        return;
    }
    glGenBuffers(1, &ring.buf);
    glBindBuffer(GL_ARRAY_BUFFER, ring.buf);
    storage(GL_ARRAY_BUFFER, StreamRing::SIZE, nullptr, GL_MAP_WRITE_BIT | k_MAP_PERSISTENT | k_MAP_COHERENT);
    ring.ptr = (u8 *)glMapBufferRange(GL_ARRAY_BUFFER, 0, StreamRing::SIZE, GL_MAP_WRITE_BIT | k_MAP_PERSISTENT | k_MAP_COHERENT);
    if (!ring.ptr) {
        LOG("[gl] the stream ring couldn't be mapped: uploads stay glBufferData\n");
        glDeleteBuffers(1, &ring.buf);
        ring.buf = 0;
        return;
    }
    LOG("[gl] stream ring: %u MB, persistently mapped\n", StreamRing::SIZE >> 20);
}

// room for bytes in the ring, aligned; ~0u if there's no ring or it doesn't fit a segment
u32 ring_alloc(u32 bytes, u32 align) {
    if (!ring.ptr || bytes > StreamRing::SEG) return ~0u;
    u32 at = (ring.at + align - 1) / align * align;
    if (at + bytes > (ring.seg + 1) * StreamRing::SEG) {  // on to the next segment, once the GPU is done with it
        ring.fence[ring.seg] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        ring.seg = (ring.seg + 1) % 4;
        ring_epoch++;
        if (GLsync f = ring.fence[ring.seg]) {
            if (glClientWaitSync(f, 0, 0) == GL_TIMEOUT_EXPIRED) {
                ring_waits++;
                const u64 w0 = armTicksToNs(armGetSystemTick());
                glClientWaitSync(f, GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000ull);
                ring_wait_ns += armTicksToNs(armGetSystemTick()) - w0;
            }
            glDeleteSync(f);
            ring.fence[ring.seg] = nullptr;
        }
        at = ring.seg * StreamRing::SEG;
    }
    ring.at = at + bytes;
    return at;
}

struct Upload {
    GLuint buf;
    u32 off;
};
// data into the ring, or into `fallback` with glBufferData; bound to target either way
Upload stream(GLenum target, const void *data, u32 bytes, u32 align, GLuint fallback) {
    const u32 at = ring_alloc(bytes, align);
    if (at != ~0u) {
        memcpy(ring.ptr + at, data, bytes);
        glBindBuffer(target, ring.buf);
        return {ring.buf, at};
    }
    glBindBuffer(target, fallback);
    glBufferData(target, std::max<u32>(bytes, 4), data, GL_STREAM_DRAW);
    return {fallback, 0};
}

// gl_draw's two uniform blocks: one the same as the last draw's, still in the ring where it was put, is left bound as it is, neither
// copied nor bound again (each glBindBufferRange makes Mesa send the block to the GPU again before the next draw)
struct UboSlot {
    u32 epoch = ~0u, off = 0, bytes = 0;
    GLuint buf = 0;
    std::vector<u8> last;
} ubo_slots[2];
u64 ubo_reused, ubo_sent;  // for the log
void hw_ubo_bind(u32 slot, const u8 *data, u32 bytes, GLuint fallback) {
    UboSlot &s = ubo_slots[slot];
    if (s.epoch == ring_epoch && s.bytes == bytes && s.buf == ring.buf && ring.buf && !memcmp(s.last.data(), data, bytes)) {
        ubo_reused++;
        return;
    }
    const Upload u = stream(GL_UNIFORM_BUFFER, data, bytes, (u32)ubo_align, fallback);
    glBindBufferRange(GL_UNIFORM_BUFFER, slot, u.buf, u.off, bytes);
    ubo_sent++;
    s.epoch = u.buf == ring.buf ? ring_epoch : ~0u, s.off = u.off, s.bytes = bytes, s.buf = u.buf;
    s.last.assign(data, data + bytes);
}
void check_gl(const char *where) {
    static u32 reported;
    if (reported > 20) return;
    for (GLenum e; (e = glGetError()) != GL_NO_ERROR;) {
        LOG("[gl] error %x after %s\n", e, where);
        reported++;
    }
}

// ---------------------------------------------------------------- shaders
GLuint compile(GLenum type, const std::string &src, const char *what) {
    static u32 n;
    LOG("[gl] compiling %s shader %u\n", what, ++n);
    GLuint s = glCreateShader(type);
    const char *p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        LOG("[gl] the %s shader didn't compile: %s\n", what, log);
        static u32 dumped;
        if (dumped++ < 3) LOG("[gl] its text:\n%s\n", src.c_str());
        glDeleteShader(s);
        return 0;
    }
    return s;
}

// the GLSL shadergen writes for GX2, as GL wants it
std::string for_gl(std::string s, bool fragment) { return shader_text::for_gl(std::move(s), fragment, gl45); }

std::string passthrough_vs() {
    std::string s = for_gl(gen_passthrough_vs(), false);
    if (!shader_text::passthrough_position(s))
        LOG("[gl] shadergen's pass-through shader has changed: its position line isn't the one this file rewrites\n");
    return s;
}

// ---------------------------------------------------------------- programs: a stage apiece, joined by pipelines, remembered
// Linking a vertex and fragment shader together took Mesa 100 to 500 ms here, and a session met 110 such pairs: 26 s of the GPU thread
// standing still (console log, 2026-11-21). Compiling them on a thread of their own, with a second context, doesn't work with this Mesa:
// the programs it made weren't names in the GPU thread's context (GL_INVALID_VALUE at every glUseProgram, a black screen with stray
// sprites), and there's no shader cache either (no program binary formats). So:
// - each stage is a separable program of its own (glCreateShaderProgramv), compiled once whatever it's paired with, and a pipeline object
//   joins a vertex and a fragment stage at no cost: about half the compiling of linking every pair;
// - each stage a session compiles is written down (sdmc:/3ds-nx/cache/<title>/stages.txt and the GLSL beside it), and the next start
//   compiles all of them before the first frame, on the GPU thread: a longer black screen at the start, then no stutter where the game
//   has been before.
// Keys: a fragment shader's (its text's, fs_draw_key), a vertex program's (vs_variant_key; 0 the pass-through shader), and the pair's from
// the two.
u32 compiled, compile_fails;
u64 compile_ns;  // time in glCreateShaderProgramv, for the log
// The last sessions' shaders still to make while the game runs (preload_step), and how far that is, for the frontend's notice
std::deque<std::pair<char, u64>> preload;
std::atomic<u32> preload_done{0}, preload_total{0};
std::atomic<u32> stages_made{0};  // (stage: every one compiled, for the frontend's bar)
u64 preload_t0;

u64 fs_key_of(const DrawState &ds) {
    u32 w[FS_KEY_WORDS];
    const u32 n = fs_key_words(ds, w);
    return fnv64(w, n * 4);
}
inline u64 pair_key(u64 vkey, u64 fk) { return vkey ? vkey * 0x100000001b3ull ^ fk : fk ^ 0x9e3779b97f4a7c15ull; }

std::unordered_map<u64, GLuint> vs_progs, fs_progs;  // separable stage programs by key (0: it failed)
std::unordered_map<u64, GLuint> pipes;               // pipelines by pair
std::unordered_map<u64, std::string> fs_sources;     // the GLSL of each fragment shader met
std::unordered_set<u64> on_card_vs, on_card_fs;      // stages in the card's list
std::string cache_dir;                               // sdmc:/3ds-nx/cache/<title id>
u32 skipped_draws, start_listed, start_done;         // for the log
u64 start_ms;

// What a draw does while its fragment shader isn't made (shader_wait in switch.txt, the menu's "Shader compile"; gl_set_shader_wait),
// 2026-12-08. 0 is what was there before, untouched. The others never compile on the GPU thread for a draw: the shader goes to a
// background thread (OpenGL: the compile thread and its shared context, started for these even with async_shaders = 0; deko3d:
// dkgl.cpp's compile thread) and the draw meanwhile is
//   1: left out;
//   2: drawn with the uber shader where that can stand in, left out where it can't;
//   3: as 2, and where the uber shader can't, drawn with the shader of the last state alike that has one (fs_like);
//   4: waited for, wait_ms a frame at most in all (shader_wait_ms), then as 3.
// A shader the background can't make (no compile thread, the compiler refused it) is never waited for: its draws go as with 0
// (wait_now, fs_pick), so a method that doesn't work out costs nothing but the glitches it was chosen with.
std::atomic<int> wait_method{0}, wait_ms{4};
const char *wait_name(int m) {
    static const char *k[] = {"as before", "draws left out", "uber shader, else left out", "uber or a similar shader, else left out",
                              "a wait each frame, then uber or a similar shader"};
    return k[m < 0 || m > 4 ? 0 : m];
}
// for the log, each 10 s: draws left out, drawn with a similar state's shader, drawn with their own after a wait; stages made on a
// background thread and on the GPU thread; the time the GPU thread spent making or waiting for shaders, and the longest one time
u64 sw_skipped, sw_like, sw_waited;
u32 sw_bg_made, sw_here_made;
u64 sw_wait_ns, sw_wait_max;
u64 wait_budget_ns;  // (method 4) what is left of this frame's wait
bool sw_counting;    // (not the start's: the bar's shaders and the uber shader's forms, before the game draws)
inline void shader_waited(u64 ns) {
    if (!sw_counting) return;
    sw_wait_ns += ns;
    if (ns > sw_wait_max) sw_wait_max = ns;
}
void shader_wait_started() {  // (ensure_gl, after the start's own shaders)
    sw_counting = true;
    const int m = wait_method.load();
    LOG("[gl] shader_wait = %d (%s%s): what a draw does while its shader is made (switch.txt, or Advanced in the menu)\n", m, wait_name(m),
        m == 4 ? (", " + std::to_string(wait_ms.load()) + " ms a frame").c_str() : "");
}

// (with no buffer of the C library's, which went to the card for each KB: 58 ms for the list of a game's states, console 2026-12-28)
std::string read_text(const std::string &path) {
    std::string s;
    if (FILE *f = fopen(path.c_str(), "rb")) {
        setvbuf(f, nullptr, _IONBF, 0);
        size_t n, at = 0;
        do {
            s.resize(at + (256u << 10));
            at += n = fread(&s[at], 1, s.size() - at, f);
        } while (n == 256u << 10);
        s.resize(at);
        fclose(f);
    }
    return s;
}
void write_text(const std::string &path, const std::string &text) {
    if (FILE *f = fopen(path.c_str(), "wb")) {
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}
// The card's list is written by a thread of its own: a file made and closed, and stages.txt opened and closed, for each new stage was a
// third of the GPU thread's time while game K met dozens of them at once (profile, 2026-12-03: fsFileWrite, fsFsCreateFile and the
// closes, 92 s in, a frame in 2 s). The GPU thread only hands over the text.
struct CardWrite {
    std::string path, text;
    bool append;
};
std::mutex cw_mu;
std::condition_variable cw_cv;
std::deque<CardWrite> cw_q;
bool cw_started, cw_busy;
// Closing (card_threads_close): the thread that tidies the card's files stops between two of them, with this held
std::mutex tidy_mu;
bool tidy_stop;
void *card_writer(void *) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3F);
    std::unordered_map<std::string, FILE *> open_files;  // the lists appended to, kept open
    for (;;) {
        std::deque<CardWrite> q;
        {
            std::unique_lock<std::mutex> lk(cw_mu);
            cw_cv.wait(lk, [] { return !cw_q.empty(); });
            q.swap(cw_q);
            cw_busy = true;
        }
        std::unordered_set<FILE *> touched;
        for (CardWrite &w : q) {
            if (!w.append) {
                if (FILE *f = fopen(w.path.c_str(), "wb")) {
                    fwrite(w.text.data(), 1, w.text.size(), f);
                    fclose(f);
                }
                continue;
            }
            FILE *&f = open_files[w.path];
            if (!f) f = fopen(w.path.c_str(), "ab");
            if (!f) continue;
            fwrite(w.text.data(), 1, w.text.size(), f);
            touched.insert(f);
        }
        for (FILE *f : touched) fflush(f);
        std::lock_guard<std::mutex> lk(cw_mu);
        cw_busy = false;
    }
}
void card_put(std::string path, std::string text, bool append) {
    {
        std::lock_guard<std::mutex> lk(cw_mu);
        if (!cw_started) {
            cw_started = true;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setstacksize(&attr, 64 << 10);
            pthread_t t;
            if (pthread_create(&t, &attr, card_writer, nullptr) == 0) pthread_detach(t);
            else cw_started = false;
            pthread_attr_destroy(&attr);
        }
        if (cw_started) {
            cw_q.push_back({std::move(path), std::move(text), append});
            cw_cv.notify_one();
            return;
        }
    }
    if (FILE *f = fopen(path.c_str(), append ? "ab" : "wb")) {  // (no thread: here, as before)
        fwrite(text.data(), 1, text.size(), f);
        fclose(f);
    }
}
void card_list_add(char kind, u64 key) {
    char line[24];
    snprintf(line, sizeof line, "%c %016llx\n", kind, (unsigned long long)key);
    card_put(cache_dir + "/stages.txt", line, true);
}
// a fragment stage's letter there: F with deko3d, G with OpenGL (another text for the same picture), by its text's key. The f of older
// builds, for both, by its state's: card_list_read
#ifdef DKGL
constexpr char k_list_fs = 'F', k_list_other = 'G';
#else
constexpr char k_list_fs = 'G', k_list_other = 'F';
#endif
void card_list_add_stage(char kind, u64 key) { card_list_add(kind == 'f' ? k_list_fs : kind, key); }

std::string stage_path(char kind, u64 k) {
    char b[48];
    snprintf(b, sizeof b, "/%cs_%016llx.glsl", kind, (unsigned long long)k);
    return cache_dir + b;
}
// a stage's text on the card. One of an older list may still have its older name (stages.old: tidy_card gives it the new one)
std::unordered_map<u64, u64> fs_file_was;  // (filled at the start, before any other thread asks)
std::string stage_text(char kind, u64 key) {
    std::string s = read_text(stage_path(kind, key));
    if (!s.empty() || kind != 'f') return s;
    if (const auto was = fs_file_was.find(key); was != fs_file_was.end()) s = read_text(stage_path(kind, was->second));
    return s.empty() ? read_text(stage_path(kind, key)) : s;  // (renamed between the two)
}

// a vertex stage as a separable program: GL wants gl_PerVertex declared for that
std::string separable_vs(std::string s) { return shader_text::separable_vs(std::move(s)); }

GLuint stage(GLenum type, const std::string &src, const char *what, u64 key) {
    LOG("[gl] compiling %s %016llx\n", what, (unsigned long long)key);
    stages_made++;
    const u64 t0 = armTicksToNs(armGetSystemTick());
    const char *p = src.c_str();
    GLuint prog = glCreateShaderProgramv(type, 1, &p);
    GLint ok = 0;
    if (prog) glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    const u64 stage_ns = armTicksToNs(armGetSystemTick()) - t0;
    shader_waited(stage_ns);  // (the GPU thread's: for the log's shader wait line)
    if (trace::on.load(std::memory_order_relaxed)) trace::add(trace::SHADER, 0, 0, trace::now() - stage_ns, trace::now());
    if (ok && sw_counting) sw_here_made++;
    {  // which ones hold the GPU thread up, for the next log (a frame is 16.7 ms)
        static u32 slow_said;
        if (sw_counting && stage_ns >= 15000000ull && slow_said++ < 60)
            LOG("[gl] the %s %016llx held the GPU thread %llu ms (%s)\n", what, (unsigned long long)key,
                (unsigned long long)(stage_ns / 1000000), ok ? "made" : "not made");
    }
    if (!ok) {
        char log[2048] = "";
        if (prog) glGetProgramInfoLog(prog, sizeof log, nullptr, log);
        LOG("[gl] the %s %016llx didn't compile: %s\n", what, (unsigned long long)key, log);
        static u32 dumped;
        if (dumped++ < 3) LOG("[gl] its text:\n%s\n", src.c_str());
        if (prog) glDeleteProgram(prog);
        compile_fails++;
        return 0;
    }
    compiled++;
    compile_ns += armTicksToNs(armGetSystemTick()) - t0;
    const u64 ms = (armTicksToNs(armGetSystemTick()) - t0) / 1000000;
    if (compiled <= 3 || ms >= 300) LOG("[gl] %s %016llx: made in %llu ms\n", what, (unsigned long long)key, (unsigned long long)ms);
    return prog;
}

#ifndef DKGL
int dk_precise = 1;  // (OpenGL: "precise" on a vertex program's position, as dk_vertex_text.h's for deko3d; a game's render.txt)
#endif
#ifdef DKGL
// With deko3d a stage is a file compiled on the PC, named by its text's hash (dkgl.cpp). Each stage's name by its key here, kept on the
// card (dkmap.txt): the next start asks for it by that name and doesn't read the text from the card at all.
extern "C" {
extern unsigned long long dkgl_last_hash;
extern char dkgl_game_pack[96];
extern int dkgl_unroll_loops;
extern int dkgl_test, dkgl_single_blend, dkgl_cpu_floats;
extern int dkgl_compile_inline;  // (dkgl.cpp) 1: a shader the card doesn't have is compiled on this thread, there and then
extern int dkgl_compile_here;    // (dkgl.cpp) 0: the console compiles nothing (its compiler differs from the PC's, or compile = 0)
void dkgl_next_draw(int kind, unsigned depth_program);  // (dkgl.cpp: depth first)
int dkgl_depth_first(void);
int dkgl_shader_pending(unsigned long long hash, int vertex);  // (dkgl.cpp) 1: with the compile thread, 2: compiled and not loaded yet
int dkgl_compile_wait(unsigned long long hash, int vertex, unsigned us);  // (dkgl.cpp) its turn next, waited for: 1 compiled
extern unsigned dkgl_compiled_gen;  // (dkgl.cpp) grows when the console has compiled a shader
void dkgl_wait(void);
int dkgl_window(unsigned w, unsigned h);  // (dkgl.cpp) the window's size; 0: it couldn't be had
}
#define DK_TEXT_LOG LOG
#define DK_TEXT_UNROLL dkgl_unroll_loops
#include "dk_vertex_text.h"
std::unordered_map<u64, u64> dk_names[2];  // vertex, fragment
// the form of vertex programs' GLSL (vp_shader): another, and the card's vertex shaders are made again. 6: 5 without "precise" on the
// position (dk_vertex_text.h's dk_precise, a game's render.txt)
int dk_vshape() { return dk_precise == 2 ? 7 : dk_precise ? 5 : 6; }  // (7: dk_precise 2)
std::unordered_set<u64> dk_loop_keys;      // vertex programs the start doesn't make (dk_names_read)
// the form of fragment states' GLSL, in the list as "F<form> key name". 1: shader_text::lean_fs's
constexpr int DK_FSHAPE = 1;
std::unordered_map<u64, u64> dk_wait_hash[2];  // vertex, fragment: stages asked for and not on the card, their shaders' names (dkgl.cpp's, by text)
void dk_names_read() {
    const std::string list = read_text(cache_dir + "/dkmap.txt");
    for (size_t at = 0; at < list.size();) {
        const size_t end = list.find('\n', at);
        const std::string line = list.substr(at, end == std::string::npos ? std::string::npos : end - at);
        at = end == std::string::npos ? list.size() : end + 1;
        unsigned long long key, name;
        int shape = 0;
        // (a vertex stage: "V<shape> key name", kept only from a build that shapes the GLSL as this one does, dk_vshape(). The old
        // "v" lines named vertex shaders from before vp_shader's dk_shape, loops and tests as they were: game K's particles drew from
        // those through every fix of them, console, 2026-12-04. Those programs are made again when a draw asks, gl_draw)
        if (line[0] == 'V') {
            if (sscanf(line.c_str(), "V%d %llx %llx", &shape, &key, &name) == 3 && shape == dk_vshape()) dk_names[0][key] = name;
            continue;
        }
        if (sscanf(line.c_str(), "F%d %llx %llx", &shape, &key, &name) == 3 && shape == DK_FSHAPE) dk_names[1][key] = name;
    }
}
// What writing a stage's text told, by the keys a draw has before the text, kept on the card for the next starts of this same build
// (known.txt). The text is only for compiling: the first draw of each program and state in a session waited for one, 1 to 8 ms, that nobody
// read when the stage was loaded already, and a scene's first picture for a dozen of them (50 ms of 74, a Switch 1, 2026-12-28).
struct KnownVs {
    u32 inputs;
    std::vector<u8> loops;
};
std::unordered_map<u64, KnownVs> known_vs;    // a vertex program's key: what vp_shader takes from its text
std::unordered_map<u64, u64> known_fs;        // a fragment state's own key: its text's (fs_draw_key)
std::unordered_map<u64, u64> known_depth;     // a fragment stage's key: its alpha test's shader by name, 0 when it needs none (depth_program)
std::string known_head;                       // the build, and the forms of text it writes. Empty: nothing is kept
bool known_new;                               // the card's file is another build's, or isn't there: the first line starts it
void known_read() {
    known_vs.clear(), known_fs.clear(), known_depth.clear(), known_head.clear();
    MemoryInfo mi = {};
    u32 page;
    if (cache_dir.empty() || dkgl_test || R_FAILED(svcQueryMemory(&mi, &page, (u64)&known_read))) return;
    const u8 *const start = (const u8 *)mi.addr;  // the program's header, with its build id: another build may write other texts
    if (mi.size < 0x80 || memcmp(start + 0x10, "NRO0", 4) != 0) return;
    char line[160];
    std::string head = "B ";
    for (u32 i = 0; i < 20; i++) snprintf(line, sizeof line, "%02x", start[0x40 + i]), head += line;
    snprintf(line, sizeof line, " %d %d %d %d", dk_vshape(), dk_flatten_ifs, dk_sel_form, dkgl_unroll_loops);
    known_head = head + line;
    const std::string list = read_text(cache_dir + "/known.txt");
    known_new = list.compare(0, known_head.size() + 1, known_head + "\n") != 0;
    if (known_new) return;
    for (size_t at = known_head.size() + 1; at < list.size();) {
        const size_t end = list.find('\n', at);
        if (end == std::string::npos) break;  // (a line cut short)
        const std::string l = list.substr(at, end - at);
        at = end + 1;
        unsigned long long key, name;
        unsigned inputs;
        int n = 0;
        // (each line ends in " .", so that one cut short, and joined to the next session's first, isn't taken for a whole one)
        if (l[0] == 'v' && sscanf(l.c_str(), "v %llx %x%n", &key, &inputs, &n) == 2 && n) {
            KnownVs k{inputs, {}};
            unsigned loop;
            for (int used = 0; sscanf(l.c_str() + n, " %u%n", &loop, &used) == 1; n += used) k.loops.push_back((u8)loop);
            if (!strcmp(l.c_str() + n, " .")) known_vs[key] = std::move(k);
        } else if (sscanf(l.c_str() + 1, " %llx %llx%n", &key, &name, &n) == 2 && n && !strcmp(l.c_str() + 1 + n, " .")) {
            if (l[0] == 's') known_fs[key] = name;
            else if (l[0] == 'd') known_depth[key] = name;
        }
    }
    LOG("[gl] from this build's last sessions: %zu vertex programs, %zu fragment states and %zu alpha tests, whose texts aren't written again\n",
        known_vs.size(), known_fs.size(), known_depth.size());
}
void known_put(const char *line) {
    if (known_head.empty()) return;
    if (known_new) card_put(cache_dir + "/known.txt", known_head + "\n", false);
    known_new = false;
    card_put(cache_dir + "/known.txt", line, true);
}
GLuint made_by_name(GLenum type, u64 hash) {
    char name[32];
    snprintf(name, sizeof name, "#dksh %016llx", (unsigned long long)hash);
    const char *np = name;
    const GLuint prog = glCreateShaderProgramv(type, 1, &np);
    GLint ok = 0;
    if (prog) glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (ok) return prog;
    if (prog) glDeleteProgram(prog);
    return 0;
}
// a stage the card's dkmap.txt names (a fragment stage's key is its name): asked for by that name (the pack has its bytes), its text never
// read from the card
bool made_by_dk_name(char kind, u64 key) {
    const std::unordered_map<u64, u64> &names = dk_names[kind == 'v' ? 0 : 1];
    const auto it = names.find(key);
    if (it == names.end() && kind == 'v') return false;
    const GLuint prog = made_by_name(kind == 'v' ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER, it == names.end() ? key : it->second);
    if (!prog) return false;
    (kind == 'v' ? vs_progs : fs_progs)[key] = prog;
    return true;
}
void dk_names_add(char kind, u64 key, u64 name) {
    if (!dk_names[kind == 'v' ? 0 : 1].emplace(key, name).second || cache_dir.empty()) return;
    // (through the card's writer thread, as stages.txt: a write and a flush here held the GPU thread for each new stage)
    char line[64];
    if (kind == 'v') snprintf(line, sizeof line, "V%d %016llx %016llx\n", dk_vshape(), (unsigned long long)key, (unsigned long long)name);
    else snprintf(line, sizeof line, "F%d %016llx %016llx\n", DK_FSHAPE, (unsigned long long)key, (unsigned long long)name);
    card_put(cache_dir + "/dkmap.txt", line, true);
}
#endif

// A text from the card's list that this GL can't take: the deko3d renderer's ("#version 450"; Mesa here is GL 4.3). One NRO has both
// renderers and they share the game's cache folder, keyed by draw state, so a start in OpenGL after one in deko3d finds deko3d's texts.
// Compiled, each failed and the failure was kept for its key: every draw went to the CPU and the uber shader, 6 fps (console, 2026-12-06).
bool card_text_foreign(const std::string &src) { return !gl45 && src.compare(0, 12, "#version 450") == 0; }
// one of the list's that isn't made from the card after all: forgotten, so the game's draw makes it from its own text and puts that on
// the card in its place
void card_stage_dropped(char kind, u64 key) {
    (kind == 'v' ? vs_progs : fs_progs).erase(key);
    (kind == 'v' ? on_card_vs : on_card_fs).erase(key);
}

// a stage, made once; one the card's list doesn't have yet goes into it, for the next start
void remember_on_card(char kind, u64 key, const std::string &src);  // below
GLuint stage_for(char kind, u64 key, const std::string &src) {
    std::unordered_map<u64, GLuint> &m = kind == 'v' ? vs_progs : fs_progs;
    if (auto it = m.find(key); it != m.end()) return it->second;
    const bool vertex = kind == 'v';
    const GLuint p = stage(vertex ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER, vertex ? separable_vs(src) : src,
                           vertex ? (key ? "vertex program" : "pass-through vertex shader") : "fragment shader", key);
    m[key] = p;
#ifdef DKGL
    if (p && key) dk_names_add(kind, key, dkgl_last_hash);
    else if (key) dk_wait_hash[vertex ? 0 : 1][key] = dkgl_last_hash;
#endif
    if (p) remember_on_card(kind, key, src);
    return p;
}

// a stage made: into the card's list, if it isn't there yet, for the next start
void remember_on_card(char kind, u64 key, const std::string &src) {
    std::unordered_set<u64> &card = kind == 'v' ? on_card_vs : on_card_fs;
    if (key && !cache_dir.empty() && !card.count(key)) {
        card.insert(key);
        card_put(stage_path(kind, key), src, false);
        card_list_add_stage(kind, key);
    }
}

// The pipeline for a pair: both stages, made on the spot if they haven't been. 0: a stage failed (the draw goes another way).
GLuint program(u64 pkey, u64 vkey, const std::string *vs, u64 fk, const std::string &fs) {
    if (auto it = pipes.find(pkey); it != pipes.end()) return it->second;
    trace::Timer timed(trace::STEP, trace::S_PAIR);
    static const std::string pass_vs = passthrough_vs();
    const GLuint v = stage_for('v', vkey, vkey ? *vs : pass_vs);
    const GLuint f = stage_for('f', fk, fs);
    GLuint pipe = 0;
    if (v && f) {
        glGenProgramPipelines(1, &pipe);
        glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, v);
        glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, f);
    }
    return pipes[pkey] = pipe;
}
// (only when it changes: both calls make Mesa validate its shaders, constants and samplers again. pipe_valid goes with state_valid:
// whatever drops set_state's record may have put a program in use or bound another pipeline)
void bind_pipeline(GLuint pipe) {
    static GLuint bound;
    if (pipe_valid && pipe == bound) return;
    glUseProgram(0);  // a program in use (presenting's, the check's) would win over the pipeline
    glBindProgramPipeline(pipe);
    bound = pipe;
    pipe_valid = true;
}

// Each fragment state met, as its key (fs_key_words), in the card's fs_keys.bin: records as the Wii U port's fs_log.bin has them (a
// length, the key). tools/switch/dk_shaders.py pregen takes it to the PC, where tools/tev_to_log.py and tools/fs_variants.py make the
// states the game's files say it will ask for and no run has reached yet, and their shaders are compiled before the console asks.
std::unordered_set<u64> fs_keys_logged;
void fs_keys_read() {  // (at start: read when the first new state came, it was a stop in the middle of a game)
    fs_keys_logged.clear();
    if (cache_dir.empty()) return;
    const std::string old = read_text(cache_dir + "/fs_keys.bin");
    for (size_t p = 0; p + 4 <= old.size();) {
        u32 n;
        memcpy(&n, old.data() + p, 4);
        if (n > FS_KEY_WORDS * 4 || p + 4 + n > old.size()) break;
        fs_keys_logged.insert(fnv64(old.data() + p + 4, n));
        p += 4 + n;
    }
}
void fs_key_log(const DrawState &ds, u64 fk) {
    if (cache_dir.empty() || !fs_keys_logged.insert(fk).second) return;
    u32 w[FS_KEY_WORDS];
    const u32 n = fs_key_words(ds, w) * 4;
    std::string rec((const char *)&n, 4);
    rec.append((const char *)w, n);
    card_put(cache_dir + "/fs_keys.bin", std::move(rec), true);
}

// A fragment stage's key is its text's, so that states with one text have one stage. By the state's own key each was another: the shader
// was there already, and the first draws of each took the uber shader until it was "made" again, one a frame. A game had met 1513 states
// with some 210 shaders between them, and entering a place meant a dozen new twins at once: the GPU at 99%, 34 frames a second (the
// user's console, 2026-12-28).
u64 fs_text_key(const std::string &src) {
#ifdef DKGL
    if (src.compare(0, 12, "#version 430") == 0) {  // (dkgl.cpp names it as the 450 one, find_shader)
        std::string same = src;
        same[10] = '5';
        return fnv64(same.data(), same.size());
    }
#endif
    return fnv64(src.data(), src.size());
}
std::unordered_map<u64, u64> fs_state_keys, fs_live_keys;  // the text's key by the state's, and by that of the state as its text is made
u64 fs_state_last, fs_draw_last;                           // (the last draw's: most often this one's too)
std::string fs_text(const DrawState &live) { return for_gl(gen_fs_glsl(live), true); }
bool stage_made(char kind, u64 key) {
    const std::unordered_map<u64, GLuint> &m = kind == 'v' ? vs_progs : fs_progs;
    const auto it = m.find(key);
    return it != m.end() && it->second;
}
u64 fs_draw_key(const DrawState &ds) {
    const u64 own = fs_key_of(ds);
    if (own == fs_state_last && fs_draw_last) return fs_draw_last;
    auto it = fs_state_keys.find(own);
#ifdef DKGL
    if (it == fs_state_keys.end())
        if (const auto k = known_fs.find(own); k != known_fs.end() && stage_made('f', k->second)) it = fs_state_keys.emplace(own, k->second).first;
#endif
    if (it == fs_state_keys.end()) {
        fs_key_log(ds, own);
        // from the state without what the shader never reads (fs_normal: operands a combiner's operation ignores, wrap modes with no
        // border) and without the stages whose result nothing reads (fs_live)
        const DrawState live = fs_live(fs_normal(ds));
        const auto [l, first] = fs_live_keys.try_emplace(fs_key_of(live));
        if (first) {
            trace::Timer t(trace::STEP, trace::S_FRAGMENT_TEXT);
            std::string src = fs_text(live);
            l->second = fs_text_key(src);
            fs_sources.try_emplace(l->second, std::move(src));
        }
        it = fs_state_keys.emplace(own, l->second).first;
#ifdef DKGL
        if (known_fs.emplace(own, l->second).second) {
            char line[64];
            snprintf(line, sizeof line, "s %016llx %016llx .\n", (unsigned long long)own, (unsigned long long)l->second);
            known_put(line);
        }
#endif
    }
    fs_state_last = own;
    return fs_draw_last = it->second;
}
const std::string &fs_source(const DrawState &ds, u64 fk) {
    auto it = fs_sources.find(fk);
    if (it != fs_sources.end()) return it->second;
    return fs_sources[fk] = fs_text(fs_live(fs_normal(ds)));
}
// for program(), which reads it only if the stage isn't made
const std::string &fs_source_to_make(const DrawState &ds, u64 fk) {
    static const std::string made;
    return stage_made('f', fk) ? made : fs_source(ds, fk);
}

// The uber fragment shaders (shadergen's gen_uber_fs): every combiner setting read from uniforms, as gx2_backend uses them for a state
// with no shader. Each new state's own shader took Mesa some 80 ms here (log, 2026-11-21: 73 in 5.9 s at start, and 217 compiled during
// one game Z3 session, each one a stutter of 2 to 5 frames). Now a state met for the first time draws with the uber shader at once; its own
// is written to the card's list, made at the next start, or now while the menu (+ and -) is open. Cube and shadow maps, the procedural
// texture, more than 4 lights, the w-buffer and the inverted scissor aren't in the uber shader: those still compile on the spot.
// The uber shader in lighter forms (2026-11-27): one that runs 6 stages, samples 3 textures and has fog costs every draw that, while
// most of the states met for the first time (2D, particles, effects) have a stage or two and one texture. Each draw takes the
// lightest that serves it (uber_variant). The full ones last, unlit then lit, as before.
struct UberForm {
    bool lit;
    u8 stages, units;
    bool fog;
};
constexpr UberForm k_uber_forms[] = {
    {false, 2, 1, false}, {false, 2, 1, true}, {false, 2, 3, false}, {false, 2, 3, true}, {false, 6, 1, false},
    {false, 6, 1, true},  {false, 6, 3, false}, {true, 2, 3, true},  {false, 6, 3, true}, {true, 6, 3, true},
};
constexpr u32 N_UBER = sizeof k_uber_forms / sizeof k_uber_forms[0];
GLuint uber_fs[N_UBER];         // (0: not made)
#ifdef DKGL
// (the test) a fragment stage to draw a check with, any made one: its points are outside the screen
GLuint fragment_for_check() {
    for (GLuint f : uber_fs)
        if (f) return f;
    for (auto &kv : fs_progs)
        if (kv.second) return kv.second;
    return 0;
}
#endif
u64 uber_form_draws[N_UBER];    // for the log
std::vector<u64> fs_pending;    // states drawn with them, their own shader still to make (compile_pending)
std::unordered_set<u64> fs_pending_set;
std::vector<std::pair<u64, std::string>> vs_pending;  // vertex programs the CPU shades for until they're made
std::unordered_set<u64> vs_pending_set;
u64 uber_draws;                 // for the log


// the lightest made form of the uber shader that serves a state, N_UBER if none
u32 uber_variant(const DrawState &ds) {
    u32 units = 0;
    for (u32 k = 0; k < 3; k++)
        if (ds.need_tex[k]) units = k + 1;
    for (u32 i = 0; i < N_UBER; i++) {
        const UberForm &f = k_uber_forms[i];
        if (uber_fs[i] && f.lit == ds.lighting && f.stages >= ds.tev_count && f.units >= units && (f.fog || !ds.fog)) return i;
    }
    return N_UBER;
}

bool uber_fits(const DrawState &ds) {
    if (!ds.need_shade || uses_proctex(ds) || ds.wbuffer || ds.scissor_mode == 1) return false;
    if (ds.need_tex[0] && !ds.tex[0].null_tex && (ds.tex[0].type == 1 || ds.tex[0].type == 2 || ds.tex[0].type == 4)) return false;
    return !ds.lighting || ds.light.num_lights <= 4;
}

// a state's key, and whether it draws with the uber shader this time
GLuint fs_request(const DrawState &ds, u64 fk);  // (below)
u64 fs_choice(const DrawState &ds, bool *uber) {
    const u64 fk = fs_draw_key(ds);
    *uber = false;
    // (its own shader that couldn't be made, 0, is the uber shader's too: with deko3d that's one still to be compiled)
    auto own = fs_progs.find(fk);
#ifdef DKGL
    // asking for one holds nothing up here: it is in memory, or goes to the console's compiler. So the first draw asks, and all that a
    // picture lacks are asked for in it (one a frame before, the last ones a third of a second later)
    if (own == fs_progs.end()) {
        if (fs_request(ds, fk)) return fk;
        own = fs_progs.find(fk);
    }
#endif
    if ((own != fs_progs.end() && own->second) || uber_variant(ds) == N_UBER || !uber_fits(ds)) return fk;
    *uber = true;
    if (own == fs_progs.end() && fs_pending_set.insert(fk).second) {
        fs_pending.push_back(fk);
        // (its text, for compile_pending: a state from the card's list had none, and was never made in that session. With deko3d, the
        // 2341 the console compiled while game K ran stayed on the uber shader, about 4 fps at 4x, 2026-12-03)
        if (!fs_sources.count(fk)) fs_source(ds, fk);
        if (!cache_dir.empty() && on_card_fs.insert(fk).second) {  // in the card's list now: the next start makes its own shader
            card_put(stage_path('f', fk), fs_source(ds, fk), false);
            card_list_add_stage('f', fk);
        }
    }
    return fk;
}

GLuint uber_pipeline(u64 vkey, const std::string *vs, u32 form) {
    if (form >= N_UBER) return 0;
    uber_form_draws[form]++;
    const u64 pk = pair_key(vkey, 0x7562657220ull + form);
    if (auto it = pipes.find(pk); it != pipes.end()) return it->second;
    static const std::string pass_vs = passthrough_vs();
    const GLuint v = stage_for('v', vkey, vkey ? *vs : pass_vs);
    GLuint pipe = 0;
    if (v && uber_fs[form]) {
        glGenProgramPipelines(1, &pipe);
        glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, v);
        glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, uber_fs[form]);
    }
    return pipes[pk] = pipe;
}

// ---------------------------------------------------------------- stages made on a thread of their own (async_shaders = 1)
// Each stage the uber shader or the CPU stands in for was made on the GPU thread, one a frame, 75 to 850 ms each: a frame that long
// (game K: 30 two-second spans under 25 fps on a first start, 2026-12-03). Now a thread of its own makes them, with a context that
// shares this one's objects, and the GPU thread only takes in what it finished. A first attempt (2026-11-21) found the programs such a
// context made weren't names in the GPU thread's; so the thread's first program is a test, and if the GPU thread can't see it, stages
// are made here as before.
struct AsyncJob {
    char kind;
    u64 key;
    std::string src;  // (empty for one from the list: the thread reads its text from the card itself)
    bool bg;  // from the last sessions' list (preload_step), after what the game draws now
};
struct AsyncDone {
    char kind;
    u64 key;
    std::string src;
    GLuint prog;
    u64 ns;
    bool bg;
};
std::mutex aq_mu;
std::condition_variable aq_cv;
std::deque<AsyncJob> aq_now, aq_bg;
std::vector<AsyncDone> aq_done;
std::atomic<int> async_state{0};  // 0: off, 1: the test is out, 2: working, -1: failed (stages made here)
EGLContext async_ctx = EGL_NO_CONTEXT;
std::unordered_set<u64> async_queued[2];  // vertex, fragment: given to the thread and not back yet (the GPU thread's)
u32 async_bg_out;                         // of those, from the list

#ifdef TORONJA_DESKTOP
// A PC's driver makes a stage's GPU code after its first draw, on a thread of its own, and the next swap waits for it: 4.9 s at a new
// scene (AMD's, 2026-12-23). So the first draw is this thread's, in its own context, and the stage is given back once that is done.
std::atomic<GLuint> warm_other[2];  // what a vertex and a fragment stage are drawn with
std::atomic<bool> warm_fresh;
void warm_here(char kind, GLuint prog) {
    static GLuint fbo, tex, wvao, pipe;
    if (warm_fresh.exchange(false)) fbo = 0;
    const GLuint other = warm_other[kind == 'v' ? 0 : 1];
    if (!other) return;
    if (!fbo) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glGenVertexArrays(1, &wvao);
        glBindVertexArray(wvao);
        glGenProgramPipelines(1, &pipe);
        glViewport(0, 0, 1, 1);
    }
    glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, kind == 'v' ? prog : other);
    glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, kind == 'v' ? other : prog);
    glBindProgramPipeline(pipe);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    // (asked for now and then, not glFinish: the driver would hold the other context's swap for as long)
    const GLsync done = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    while (glClientWaitSync(done, GL_SYNC_FLUSH_COMMANDS_BIT, 0) == GL_TIMEOUT_EXPIRED) svcSleepThread(2000000);
    glDeleteSync(done);
}
#endif

void *async_main(void *) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3E);  // below the game's threads (0x3B) and the GPU thread
    eglBindAPI(EGL_OPENGL_API);
    if (!eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, async_ctx)) {
        LOG("[gl] the compile thread can't take its context (%x): stages are made on the GPU thread\n", eglGetError());
        async_state = -1;
        return nullptr;
    }
    leave::at_end([] { eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); });
    for (;;) {
        AsyncJob j;
        {
            std::unique_lock<std::mutex> lk(aq_mu);
            aq_cv.wait(lk, [] { return !aq_now.empty() || !aq_bg.empty(); });
            std::deque<AsyncJob> &q = aq_now.empty() ? aq_bg : aq_now;
            j = std::move(q.front());
            q.pop_front();
        }
        if (j.src.empty()) {
            j.src = stage_text(j.kind, j.key);
            if (j.kind == 'f') j.src = shader_text::lean_fs(std::move(j.src));
        }
        if (j.src.empty() || (j.bg && card_text_foreign(j.src))) {  // (no text on the card for this GL after all: given back as not tried)
            std::lock_guard<std::mutex> lk(aq_mu);
            aq_done.push_back({j.kind, j.key, std::string(), 0, ~0ull, j.bg});
            continue;
        }
        const u64 t0 = armTicksToNs(armGetSystemTick());
        const std::string text = j.kind == 'v' ? separable_vs(j.src) : j.src;
        const char *p = text.c_str();
        GLuint prog = glCreateShaderProgramv(j.kind == 'v' ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER, 1, &p);
        GLint ok = 0;
        if (prog) glGetProgramiv(prog, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = "";
            if (prog) glGetProgramInfoLog(prog, sizeof log, nullptr, log);
            LOG("[gl] the compile thread's %c stage %016llx didn't compile: %s\n", j.kind, (unsigned long long)j.key, log);
            if (prog) glDeleteProgram(prog);
            prog = 0;
        }
#ifdef TORONJA_DESKTOP
        const u64 t1 = armTicksToNs(armGetSystemTick());
        if (prog) warm_here(j.kind, prog);
        if (static const bool times = getenv("TORONJA_GL_TIMES"); times)
            LOG("[gl times] %c stage %016llx: %llu ms, its first draw %llu ms (%zu letters)\n", j.kind, (unsigned long long)j.key, (unsigned long long)((t1 - t0) / 1000000),
                (unsigned long long)((armTicksToNs(armGetSystemTick()) - t1) / 1000000), text.size());
#endif
        // (no glFinish: Mesa compiles and links on the CPU, done when the call returns, and a finish here touched the screen's fences,
        // which nouveau shares between contexts without a lock: game K closed with an error 30 s in, 2026-12-03)
        const u64 ns = armTicksToNs(armGetSystemTick()) - t0;
        std::lock_guard<std::mutex> lk(aq_mu);
        aq_done.push_back({j.kind, j.key, std::move(j.src), prog, ns, j.bg});
    }
}

extern bool state_valid;  // (below: set_state's record)
std::deque<AsyncDone> warm_q;  // back from the thread, not drawn with yet (async_step)
u64 warm_ns, warm_n;           // for the log

// one draw with a stage, into a 1x1 target, so Mesa makes its GPU code now (the state's records dropped: gl_draw sets all again)
void async_warm(char kind, GLuint prog) {
    static GLuint fbo, tex, wvao;
    const GLuint other = kind == 'v' ? uber_fs[0] : (vs_progs.count(0) ? vs_progs[0] : 0);
    if (!other) return;
    if (!fbo) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
        glGenVertexArrays(1, &wvao);
    }
    const u64 t0 = armTicksToNs(armGetSystemTick());
    GLuint pipe = 0;
    glGenProgramPipelines(1, &pipe);
    glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, kind == 'v' ? prog : other);
    glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, kind == 'v' ? other : prog);
    glUseProgram(0);
    glBindProgramPipeline(pipe);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glBindVertexArray(wvao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(vao);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBindProgramPipeline(0);
    glDeleteProgramPipelines(1, &pipe);
    state_valid = pipe_valid = false;
    const u64 ns = armTicksToNs(armGetSystemTick()) - t0;
    warm_ns += ns;
    shader_waited(ns);
    if (++warm_n <= 3 || ns >= 100000000ull)
        LOG("[gl] a %c stage drawn with first, %llu ms (%llu so far, %.1f ms each)\n", kind, (unsigned long long)(ns / 1000000),
            (unsigned long long)warm_n, warm_ns / 1e6 / warm_n);
}

// one back from the thread: drawn with once, then the draws' own (warm false: a draw waited for it, fs_wait, and is its first; the
// 1x1 draw would drop the target and state that draw has set)
void async_publish(AsyncDone &d, bool warm = true) {
    async_queued[d.kind == 'v' ? 0 : 1].erase(d.key);
    if (d.bg) async_bg_out--;
    std::unordered_map<u64, GLuint> &m = d.kind == 'v' ? vs_progs : fs_progs;
    if (d.ns == ~0ull || (d.bg && !d.prog)) {  // (not tried, or the card's text failed: the game's draw makes it from its own)
        if (d.bg && !m.count(d.key)) {
            if (d.ns != ~0ull) compile_fails++;
            card_stage_dropped(d.kind, d.key);
        }
        return;
    }
    if (m.count(d.key)) {  // made here meanwhile (a draw that couldn't wait)
        if (d.prog && m[d.key] != d.prog) glDeleteProgram(d.prog);
        return;
    }
    if (!k_desktop && d.prog && warm) async_warm(d.kind, d.prog);  // (a PC's: drawn with already, warm_here)
    m[d.key] = d.prog;
    if (!d.prog) {
        compile_fails++;
        return;
    }
    compiled++;
    sw_bg_made++;
    compile_ns += d.ns;
    if (d.bg) start_done++;
    if (d.ns >= 300000000ull) LOG("[gl] %c stage %016llx: made on the compile thread in %llu ms\n", d.kind, (unsigned long long)d.key, (unsigned long long)(d.ns / 1000000));
    remember_on_card(d.kind, d.key, d.src);
}

void async_push(char kind, u64 key, std::string src, bool bg) {
    if (!async_queued[kind == 'v' ? 0 : 1].insert(key).second) return;
    if (bg) async_bg_out++;
    {
        std::lock_guard<std::mutex> lk(aq_mu);
        (bg ? aq_bg : aq_now).push_back({kind, key, std::move(src), bg});
    }
    aq_cv.notify_one();
}

// whether stages go to the compile thread: async_shaders = 1, or a shader_wait method (all of them need it). Back at 0 from the menu
// with async_shaders = 0, the thread stays and is given nothing more: stages are made here, as before it started
bool async_wanted() { return switch_async_shaders() || wait_method.load(std::memory_order_relaxed) != 0; }
bool async_tried;  // (async_start once: at the first GL work, or when the menu first chooses a method, gl_present)

// at the GPU thread's first GL work: the second context, the thread, and its test (the pass-through vertex shader)
void async_start() {
#ifdef DKGL
    return;  // (deko3d's stages are loaded, not compiled: dkgl.cpp has its own thread for those it must compile)
#endif
    if (async_tried || !async_wanted()) return;
    async_tried = true;
    eglBindAPI(EGL_OPENGL_API);  // (per thread: this one's was still OpenGL ES, and the desktop attributes were refused, 0x3004)
    async_ctx = eglCreateContext(egl_display, egl_cfg, egl_context, egl_ctx_attr);
    if (async_ctx == EGL_NO_CONTEXT) {
        LOG("[gl] no shared context for a compile thread (%x): stages are made on the GPU thread\n", eglGetError());
        return;
    }
    async_state = 1;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 4 << 20);  // Mesa's compiler goes deep
    pthread_t t;
    if (pthread_create(&t, &attr, async_main, nullptr)) {
        LOG("[gl] no compile thread: stages are made on the GPU thread\n");
        async_state = -1;
    } else {
        pthread_detach(t);
        // the test: a program with a uniform only it has, looked up by name on this side (a program of this context's own with the same
        // number passed a test that only asked whether the number was a program: 2026-12-03)
        std::lock_guard<std::mutex> lk(aq_mu);
        aq_now.push_back({'t', 0, "#version 430 core\nuniform vec4 async_probe_5a3c;\nlayout(location = 0) out vec4 o;\nvoid main() { o = async_probe_5a3c; }\n", false});
        aq_cv.notify_one();
    }
    pthread_attr_destroy(&attr);
}

void loading_screen(u32 done, u32 total);  // (below)

// The uber shader's forms, before the game draws anything: about 20 s with a black screen (game Z3, 2026-12-03), every start, as
// this Mesa can't keep programs on the card. A progress bar shows meanwhile. (Made on the compile thread as well, they took longer: both
// threads ran on one core, and that thread's programs weren't names in this context at all, 2026-12-03.)
void make_uber_shaders() {
    if (!switch_uber_mode()) return;
    const u64 t0 = armTicksToNs(armGetSystemTick());
    eglSwapInterval(egl_display, 0);  // the loading screen doesn't wait for the display
    for (u32 i = 0; i < N_UBER; i++) {
        loading_screen(i, N_UBER);
        const UberForm &f = k_uber_forms[i];
        uber_fs[i] = stage(GL_FRAGMENT_SHADER, for_gl(gen_uber_fs(f.lit, f.stages, f.units, f.fog), true),
                           f.lit ? "lit uber fragment shader" : "uber fragment shader", (u64)f.lit | (u64)f.stages << 8 | (u64)f.units << 16 | (u64)f.fog << 24);
    }
    loading_screen(N_UBER, N_UBER);
    eglSwapInterval(egl_display, switch_vsync() ? 1 : 0);
    LOG("[gl] the uber shader's %u forms made in %llu ms\n", N_UBER, (unsigned long long)((armTicksToNs(armGetSystemTick()) - t0) / 1000000));
}

#ifdef TORONJA_DESKTOP
// The first draws of what was made before the game starts (warm_here), behind the same bar
void warm_all() {
    static const std::string pass_vs = passthrough_vs();
    const GLuint pass = stage_for('v', 0, pass_vs);
    const u64 t0 = armTicksToNs(armGetSystemTick());
    std::vector<std::pair<char, GLuint>> all;
    for (const GLuint p : uber_fs)
        if (p) all.push_back({'f', p});
    for (const auto &[k, p] : fs_progs)
        if (p) all.push_back({'f', p});
    const GLuint first = all.empty() ? 0 : all[0].second;
    for (const auto &[k, p] : vs_progs)
        if (p && k) all.push_back({'v', p});
    warm_other[0] = first, warm_other[1] = pass;
    eglSwapInterval(egl_display, 0);
    u32 i = 0;
    for (const auto &[kind, p] : all) {
        loading_screen(i++, (u32)all.size());
        warm_here(kind, p);
    }
    glBindVertexArray(vao);
    glBindProgramPipeline(0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    state_valid = pipe_valid = false;
    warm_fresh = true;  // (its objects are this context's: the thread makes its own)
    eglSwapInterval(egl_display, switch_vsync() ? 1 : 0);
    LOG("[gl] %zu shaders drawn with once, in %llu ms\n", all.size(), (unsigned long long)((armTicksToNs(armGetSystemTick()) - t0) / 1000000));
}
#endif

// each frame: what the thread finished goes into the maps, and what's waiting goes to it. false: stages are made here (as before)
bool async_step() {
    const int st = async_state.load();
    if (st <= 0) return false;
    std::vector<AsyncDone> done;
    {
        std::lock_guard<std::mutex> lk(aq_mu);
        done.swap(aq_done);
    }
    for (AsyncDone &d : done) {
        if (d.kind == 't') {  // the test
            while (glGetError() != GL_NO_ERROR) {}
            GLint ok = 0;
            if (d.prog && glIsProgram(d.prog)) glGetProgramiv(d.prog, GL_LINK_STATUS, &ok);
            if (ok && glGetUniformLocation(d.prog, "async_probe_5a3c") >= 0 && glGetError() == GL_NO_ERROR) {
                async_state = 2;
                LOG("[gl] the compile thread's programs are this context's too: stages are made there, %llu ms for the first\n",
                    (unsigned long long)(d.ns / 1000000));
            } else {
                async_state = -1;
                LOG("[gl] the compile thread's programs aren't this context's (program %u): stages are made on the GPU thread\n", d.prog);
                return false;
            }
            continue;
        }
        warm_q.push_back(std::move(d));
    }
    // Mesa 20 makes the GPU's code for a program on the context that draws with it, at its first draw (some 30 ms): 64 new ones at once
    // were 2 s with one frame shown in game K (2026-12-03). So each is drawn once into a 1x1 target first, as many as fit 4 ms a frame (one
    // at least), and only then used; the uber shader and the CPU stand in until then.
    const u64 w0 = armTicksToNs(armGetSystemTick());
    for (bool first = true; !warm_q.empty(); first = false) {
        if (!first && armTicksToNs(armGetSystemTick()) - w0 > 4000000) break;
        AsyncDone d = std::move(warm_q.front());
        warm_q.pop_front();
        async_publish(d);
    }
    if (async_state.load() != 2) return true;  // (the test isn't back: what's waiting waits)
#ifdef TORONJA_DESKTOP
    warm_other[0] = uber_fs[0], warm_other[1] = vs_progs.count(0) ? vs_progs[0] : 0;
#endif
    if (!async_wanted()) return false;         // (the menu's shader_wait back at 0: what the thread had is taken in above, the rest is made here)
    for (auto &[key, src] : vs_pending)
        if (!vs_progs.count(key)) async_push('v', key, std::move(src), false);
    vs_pending.clear();
    vs_pending_set.clear();
    for (const u64 fk : fs_pending) {
        if (fs_progs.count(fk)) continue;
        const auto src = fs_sources.find(fk);
        if (src != fs_sources.end()) async_push('f', fk, src->second, false);
    }
    fs_pending.clear();
    return true;
}

// A state the uber shader can't stand in for (cube and shadow maps, the procedural texture, more than 4 lights...), its own shader not made
// yet: with the compile thread working, it goes there and the draw is left out until it's back, a moment's glitch instead of a frame of
// half a second (game K: 460 and 537 ms, two in a row, 2026-12-03). true: leave the draw out.
bool fs_deferred(const DrawState &ds, u64 fk) {
    if (async_state.load() != 2 || !async_wanted() || fs_progs.count(fk)) return false;
    async_push('f', fk, fs_source(ds, fk), false);
    skipped_draws++;
    return true;
}

// ---------------------------------------------------------------- shader_wait: what a draw does while its shader is made (2026-12-08)
// The method in force: the one asked for while a background thread can make shaders, else 0 (said once in the log).
int wait_now() {
    const int m = wait_method.load(std::memory_order_relaxed);
    if (!m) return 0;
#ifdef DKGL
    const bool ready = dkgl_compile_here != 0, never = !ready;
#else
    const int st = async_state.load();
    const bool ready = st == 2, never = async_tried && st <= 0;  // (1: its test is out, a few frames)
#endif
    if (ready) return m;
    static bool told;
    if (never && !told) {
        told = true;
        LOG("[gl] shader_wait = %d needs shaders made on a background thread, and there is none here: as shader_wait = 0\n", m);
    }
    return 0;
}

// a state's shader asked for, for the first time: the program if it is there at once (deko3d: the pack has it), else 0 and it is
// with the background thread. Into the card's list either way, as fs_choice puts a state the uber shader stands in for.
GLuint fs_request(const DrawState &ds, u64 fk) {
    const std::string &src = fs_source(ds, fk);
    remember_on_card('f', fk, src);
#ifdef DKGL
    return stage_for('f', fk, src);  // (loaded from the pack, or to dkgl.cpp's compile thread: compile_later)
#else
    async_push('f', fk, src, false);
    return 0;
#endif
}
// whether the background still has it: one it gave up (failed) or never took is not waited for
bool fs_in_background(u64 fk) {
#ifdef DKGL
    const auto it = dk_wait_hash[1].find(fk);
    return it != dk_wait_hash[1].end() && dkgl_shader_pending(it->second, 0) == 1;
#else
    return async_queued[1].count(fk) != 0;
#endif
}

// (methods 3 and 4) The last state with a shader of its own, by what the shader reads beside the combiner: shading at all, lighting,
// fog, the procedural texture, which units have a texture and unit 0's kind. A state alike draws with that shader until its own is
// made: this draw's uniforms and textures, the other's combiner, so about its colours where it would be missing. First one with as
// many stages and the same alpha test, then any.
std::unordered_map<u64, u64> like_exact, like_loose;
u64 like_last;  // (like_note: the state noted last)
u64 like_sig(const DrawState &ds, bool exact) {
    u32 w[2] = {0, 0};
    w[0] = (u32)ds.need_shade | (u32)ds.lighting << 1 | (u32)ds.fog << 2 | (u32)(ds.need_shade && uses_proctex(ds)) << 3;
    for (u32 k = 0; k < 3; k++) w[0] |= (u32)(ds.need_tex[k] && !ds.tex[k].null_tex) << (4 + k);
    w[0] |= (u32)(ds.tex[0].type & 15) << 8;
    if (exact) w[1] = 1 | (u32)ds.tev_count << 4 | (u32)(ds.alpha_test ? 1 + (ds.alpha_func & 15) : 0) << 12;
    return fnv64(w, sizeof w);
}
void like_note(const DrawState &ds, u64 fk) {
    if (fk == like_last) return;  // (usually the same state as the last draw)
    like_last = fk;
    like_exact[like_sig(ds, true)] = fk;
    like_loose[like_sig(ds, false)] = fk;
}
bool like_find(const DrawState &ds, u64 *fk) {
    for (int exact = 1; exact >= 0; exact--) {
        const auto &m = exact ? like_exact : like_loose;
        const auto it = m.find(like_sig(ds, exact != 0));
        if (it == m.end()) continue;
        const auto p = fs_progs.find(it->second);
        if (p == fs_progs.end() || !p->second) continue;
        *fk = it->second;
        return true;
    }
    return false;
}

// (method 4) the shader waited for, what is left of this frame's wait at most: its program, or 0 (the time ran out, or it failed)
GLuint fs_wait(const DrawState &ds, u64 fk) {
    const u64 t0 = armTicksToNs(armGetSystemTick()), budget = wait_budget_ns;
    GLuint p = 0;
#ifdef DKGL
    const auto it = dk_wait_hash[1].find(fk);
    if (it != dk_wait_hash[1].end() && dkgl_compile_wait(it->second, 0, (unsigned)(budget / 1000))) {
        fs_progs.erase(fk);  // (kept as not made: asked for again, it is loaded from what the thread compiled)
        p = stage_for('f', fk, fs_source(ds, fk));
    }
#else
    AsyncDone got;
    bool have = false;
    for (auto w = warm_q.begin(); w != warm_q.end(); ++w)  // (back already, waiting its turn to be drawn with first: async_step)
        if (w->kind == 'f' && w->key == fk) {
            got = std::move(*w);
            warm_q.erase(w);
            have = true;
            break;
        }
    for (bool first = true; !have; first = false) {
        {
            std::lock_guard<std::mutex> lk(aq_mu);
            if (first)  // its turn next
                for (auto j = aq_now.begin(); j != aq_now.end(); ++j)
                    if (j->kind == 'f' && j->key == fk) {
                        AsyncJob job = std::move(*j);
                        aq_now.erase(j);
                        aq_now.push_front(std::move(job));
                        break;
                    }
            for (auto d = aq_done.begin(); d != aq_done.end(); ++d)
                if (d->kind == 'f' && d->key == fk) {
                    got = std::move(*d);
                    aq_done.erase(d);
                    have = true;
                    break;
                }
        }
        if (have || armTicksToNs(armGetSystemTick()) - t0 >= budget) break;
        svcSleepThread(250000);
    }
    if (have) {
        async_publish(got, false);
        const auto made = fs_progs.find(fk);
        p = made != fs_progs.end() ? made->second : 0;
    }
#endif
    const u64 dt = armTicksToNs(armGetSystemTick()) - t0;
    wait_budget_ns = p ? budget - std::min(dt, budget) : 0;  // (not there in time: the rest of the frame doesn't wait again)
    shader_waited(dt);
    return p;
}

// What a draw's fragment state draws with. how: its own shader (made on the spot if method 0 says so: program), the uber shader,
// another state's (like), or nothing (the draw is left out).
enum { FS_OWN, FS_UBER, FS_LIKE, FS_SKIP };
struct FsPick {
    u64 fk;
    int how;
    u64 like;
};
FsPick fs_as_before(const DrawState &ds) {  // (shader_wait = 0: fs_choice and fs_deferred, as every draw had them)
    bool uber;
    FsPick r{fs_choice(ds, &uber), FS_OWN, 0};
    r.how = uber ? FS_UBER : fs_deferred(ds, r.fk) ? FS_SKIP : FS_OWN;
    return r;
}
#ifdef DKGL
// A state's alpha test alone (shader_text::alpha_only_fs), for a draw that leaves its depth first: asked for once, 0 until it is made
struct DepthProgram {
    GLuint prog = 0;
    u64 hash = 0;
    bool never = false;
};
std::unordered_map<u64, DepthProgram> depth_programs;
GLuint depth_program(const DrawState &ds, u64 fk) {
    const auto [it, first] = depth_programs.try_emplace(fk);
    DepthProgram &x = it->second;
    if (x.prog || x.never || (!first && dkgl_shader_pending(x.hash, 0) == 1)) return x.prog;
    const auto known = known_depth.find(fk);
    if (first && known != known_depth.end()) {
        if (!known->second) {
            x.never = true;
            return 0;
        }
        if ((x.prog = made_by_name(GL_FRAGMENT_SHADER, known->second))) return x.prog;
    }
    const auto note = [&](u64 name) {
        if (!known_depth.emplace(fk, name).second) return;
        char line[64];
        snprintf(line, sizeof line, "d %016llx %016llx .\n", (unsigned long long)fk, (unsigned long long)name);
        known_put(line);
    };
    const std::string text = shader_text::alpha_only_fs(fs_source(ds, fk));
    if (text.empty()) {
        x.never = true;
        note(0);
        return 0;
    }
    const char *p = text.c_str();
    const GLuint made = glCreateShaderProgramv(GL_FRAGMENT_SHADER, 1, &p);
    x.hash = dkgl_last_hash;
    GLint ok = 0;
    if (made) glGetProgramiv(made, GL_LINK_STATUS, &ok);
    if (ok) note(x.hash);
    if (ok) return x.prog = made;
    if (made) glDeleteProgram(made);
    if (!dkgl_shader_pending(x.hash, 0)) x.never = true;  // (nothing compiles here, or it can't be)
    return 0;
}
#endif
FsPick fs_pick(const DrawState &ds) {
    const int m = wait_now();
    if (!m) return fs_as_before(ds);
    FsPick r{fs_draw_key(ds), FS_OWN, 0};
    const auto own = fs_progs.find(r.fk);
    GLuint p = own != fs_progs.end() ? own->second : 0;
    if (own == fs_progs.end()) p = fs_request(ds, r.fk);
#ifdef DKGL
    else if (!p) {  // (compiled since: loaded now, not at the frame's end)
        const auto h = dk_wait_hash[1].find(r.fk);
        if (h != dk_wait_hash[1].end() && dkgl_shader_pending(h->second, 0) == 2) {
            fs_progs.erase(r.fk);
            p = stage_for('f', r.fk, fs_source(ds, r.fk));
        }
    }
#endif
    if (!p && !fs_in_background(r.fk)) return fs_as_before(ds);  // (it failed, or nothing is making it: no draw waits for that)
    if (!p && m == 4 && wait_budget_ns) {
        p = fs_wait(ds, r.fk);
        if (p) sw_waited++;
    }
    if (p) {
        if (m >= 3) like_note(ds, r.fk);
        return r;
    }
    if (m >= 2 && uber_variant(ds) != N_UBER && uber_fits(ds)) {
        r.how = FS_UBER;
        return r;
    }
    if (m >= 3 && like_find(ds, &r.like)) {
        r.how = FS_LIKE;
        sw_like++;
        return r;
    }
    r.how = FS_SKIP;
    sw_skipped++;
    return r;
}
GLuint program_for(const DrawState &ds);  // (below)
// the pipeline for a pick that draws (not FS_SKIP), as program() and uber_pipeline() give it
GLuint pick_pipeline(const FsPick &pick, const DrawState &ds, u64 vkey, const std::string *vs) {
    static const std::string made;  // (a similar state's stage is made already: its text isn't asked for)
    if (pick.how == FS_UBER) return uber_pipeline(vkey, vs, uber_variant(ds));
    if (pick.how == FS_LIKE) return program(pair_key(vkey, pick.like), vkey, vs, pick.like, made);
    if (!vkey) return program_for(ds);  // (triangles the CPU shaded: the state's text only if the pipeline isn't made)
    return program(pair_key(vkey, pick.fk), vkey, vs, pick.fk, fs_source_to_make(ds, pick.fk));
}

// one of the states the uber shader stands in for gets its own (gl_present, each frame)
bool compile_pending() {  // true: it made one
    if (async_step()) return false;  // (the compile thread makes them: the list's go to it too, preload_step)
#ifdef DKGL
    // Shaders the console compiled (dkgl.cpp's compile thread) since the last look: the fragment stages now, all of them, the vertex programs
    // as their draws come (gl_draw), the pipelines as they're asked for. Those still with the compiler are left alone (every one was
    // asked for again at each that was ready, one a frame, and the ready one waited behind them).
    static unsigned gen_seen;
    if (const unsigned gen = __atomic_load_n(&dkgl_compiled_gen, __ATOMIC_ACQUIRE); gen != gen_seen) {
        gen_seen = gen;
        auto state = [](int fragment, u64 key) {  // (as dkgl_shader_pending's; 2 too for one that nobody has asked for by its text)
            const auto h = dk_wait_hash[fragment].find(key);
            return h == dk_wait_hash[fragment].end() ? 2 : dkgl_shader_pending(h->second, !fragment);
        };
        for (auto it = vs_progs.begin(); it != vs_progs.end();) it = it->second || state(0, it->first) == 1 ? std::next(it) : vs_progs.erase(it);
        std::vector<u64> ready;
        for (const auto &[key, prog] : fs_progs)
            if (!prog && state(1, key) == 2) ready.push_back(key);
        for (const u64 key : ready) {
            fs_progs.erase(key);
            if (const auto src = fs_sources.find(key); src != fs_sources.end() && stage_for('f', key, src->second)) dk_wait_hash[1].erase(key);
        }
        for (auto it = pipes.begin(); it != pipes.end();) it = it->second ? std::next(it) : pipes.erase(it);
    }
#endif
    while (!vs_pending.empty()) {  // vertex programs first: their draws are shaded on the CPU meanwhile, the slower stand-in
        auto [key, src] = std::move(vs_pending.back());
        vs_pending.pop_back();
        vs_pending_set.erase(key);
        if (vs_progs.count(key)) continue;
        stage_for('v', key, src);
        return true;
    }
    while (!fs_pending.empty()) {
        const u64 fk = fs_pending.back();
        fs_pending.pop_back();
        if (fs_progs.count(fk)) continue;
        const auto src = fs_sources.find(fk);
        if (src == fs_sources.end()) continue;
        stage_for('f', fk, src->second);
        return true;
    }
    return false;
}

// a stage of the card's list from its text there; false: it isn't made (the game's draw does, from its own text)
bool made_from_card(char kind, u64 key) {
    std::string src = stage_text(kind, key);
#ifdef DKGL
    if (kind == 'v' && src.find("for (int it") != std::string::npos) return false;  // (as dk_names_read: made when a draw asks)
#endif
    if (kind == 'f') src = shader_text::lean_fs(std::move(src));  // (an older build's text)
    if (src.empty() || card_text_foreign(src)) {
        card_stage_dropped(kind, key);
        return false;
    }
    if (kind == 'f') {  // (the other renderer's text for the same picture has another key here)
        const u64 here = fs_text_key(src);
        if (here != key && fs_progs.count(here)) return true;
        key = here;
    }
    if (stage_for(kind, key, src)) return true;
    card_stage_dropped(kind, key);
    return false;
}

// The last sessions' shaders, one a frame, while the game already runs (preload = 1), as Dusklight's pipeline cache has it on the Switch
// (github.com/HayatoG/dusklight: known pipelines compiled in the background, a notice with the count, what isn't ready drawn later):
// the half minute the bar took is spent in the title screen instead. There a worker thread compiles; this Mesa compiles on the thread
// that has the context only, so each is a long frame (some 75 ms) while it lasts. What the game draws now goes first (compile_pending,
// its stand-ins the uber shader and the CPU's vertex shading); this fills in the rest of the list.
void preload_step() {
    const u64 t0 = armTicksToNs(armGetSystemTick());
    const int ast = async_wanted() ? async_state.load() : 0;
    if (ast == 1) return;  // (until the compile thread's test is back)
    while (!preload.empty()) {
        if (ast == 2 && async_bg_out >= 4) break;  // (a few at a time: what the game asks for meanwhile goes first)
        const auto [kind, key] = preload.front();
        preload.pop_front();
        preload_done++;
        if ((kind == 'v' ? vs_progs : fs_progs).count(key)) continue;  // made meanwhile, for a draw
#ifdef DKGL
        if (kind == 'v' && dk_loop_keys.count(key)) continue;
        if (made_by_dk_name(kind, key)) {  // by its name: no text read
            compiled++, start_done++;
            if (armTicksToNs(armGetSystemTick()) - t0 > 3000000) break;
            continue;
        }
        if (kind == 'v') continue;  // (its text on the card may be of an older form: made when a draw asks, vp_shader)
#endif
        if (ast == 2) {  // (the compile thread reads the text: no card reads on this thread)
            async_push(kind, key, std::string(), true);
            continue;
        }
        if (made_from_card(kind, key)) start_done++;
        // (one that Mesa compiles takes far longer than this, so it's one a frame; ones only loaded, with deko3d, go several a frame)
        if (armTicksToNs(armGetSystemTick()) - t0 > 3000000) break;
    }
    if (preload.empty() && !async_bg_out && preload_total && preload_t0) {
        start_ms = (armTicksToNs(armGetSystemTick()) - preload_t0) / 1000000;
        preload_t0 = 0;
        preload_done = preload_total.load();
        LOG("[gl] the last sessions' %u shaders are all made, %llu ms after the game started (%llu ms of it compiling, %.0f ms a shader)\n",
            start_listed, (unsigned long long)start_ms, (unsigned long long)(compile_ns / 1000000), compiled ? compile_ns / 1e6 / compiled : 0.0);
    }
}

// for triangles the CPU shaded: the pass-through vertex shader
GLuint program_for(const DrawState &ds) {
    const u64 fk = fs_draw_key(ds), pk = pair_key(0, fk);
    if (auto it = pipes.find(pk); it != pipes.end()) return it->second;
    return program(pk, 0, nullptr, fk, fs_source_to_make(ds, fk));
}

// at start (metal_init): where the card's list is
void prepare_cache() {
    char dir[64];
    snprintf(dir, sizeof dir, CARD "/3ds-nx/cache/%016llx", (unsigned long long)g_game.program_id);
    mkdir(CARD "/3ds-nx/cache", 0777);
    mkdir(dir, 0777);
    cache_dir = dir;
#ifdef DKGL
    snprintf(dkgl_game_pack, sizeof dkgl_game_pack, "%s", dir);  // (dkgl.cpp: the game's own shader pack, there)
#endif
}

// The window's size (output_size.h), where the renderer can change it (dkgl.cpp's; with OpenGL it stays at 1280x720).
int win_w = 1280, win_h = 720;
std::atomic<int> output_lines{0};  // 0: the display's own
void output_take(int w, int h) {
#ifdef DKGL
    if (dkgl_window(w, h)) win_w = w, win_h = h;
    LOG("[gl] the picture goes out at %dx%d%s\n", win_w, win_h, win_h == h ? "" : ": a larger one couldn't be made");
#elif defined(TORONJA_DESKTOP)
    desktop::surface_size(win_w = w, win_h = h);
    LOG("[gl] the picture is %dx%d\n", win_w, win_h);
#else
    (void)w, (void)h;
#endif
}
void output_first() {
    int w, h;
    output::size(output_lines.load(), &w, &h);
    output_take(w, h);
}
// before each picture: whether its size is still the right one (asked twice a second, and at once when something changed)
void output_step() {
    static int docked = -1, asked = -1, refused = 0;
    static u64 next;
    const int d = appletGetOperationMode() == AppletOperationMode_Console, a = output_lines.load();
    if (d == docked && a == asked && g_frame < next) return;
    if (d != docked || a != asked) refused = 0;
    docked = d, asked = a, next = g_frame + 30;
    int w, h;
    output::size(output_lines.load(), &w, &h);
    if (output::slowest_us > 5000) LOG("[gl] the system took %.1f ms to tell the display's size\n", output::slowest_us.exchange(0) / 1000.0);
    if (h == win_h || h == refused) return;
    output_take(w, h);
    if (h != win_h) refused = h;
}
// a place of the 1280x720 picture in the window's pixels
int win_x(int x) { return (x * win_w + 640) / 1280; }
int win_y(int y) { return (y * win_h + 360) / 720; }
void window_scissor(int x, int y, int w, int h) {  // (y from the top)
    glScissor(win_x(x), win_h - win_y(y + h), win_x(x + w) - win_x(x), win_y(y + h) - win_y(y));
}

// A progress bar while the card's shaders are made (half a minute of black screen otherwise): a bar and "made / all" in seven-segment
// digits, all of it scissored glClears (no shader to compile first), shown at most 4 times a second and without waiting for the screen's
// refresh, so the cost is a few ms a second.
void loading_screen(u32 done, u32 total) {
    static u64 last;
    const u64 t = armTicksToNs(armGetSystemTick());
    if (done && done < total && t - last < 250000000ull) return;
    last = t;
    auto rect = [](int x, int y, int w, int h, float r, float g, float b) {  // y from the top
        window_scissor(x, y, w, h);
        glClearColor(r, g, b, 1);
        glClear(GL_COLOR_BUFFER_BIT);
    };
    static const u8 k_seg[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};  // a b c d e f g
    auto digit = [&](int x, int y, int d) {  // 24 x 44
        const u8 m = k_seg[d];
        const float c = 0.85f;
        if (m & 0x01) rect(x + 4, y, 16, 4, c, c, c);
        if (m & 0x02) rect(x + 20, y + 4, 4, 16, c, c, c);
        if (m & 0x04) rect(x + 20, y + 24, 4, 16, c, c, c);
        if (m & 0x08) rect(x + 4, y + 40, 16, 4, c, c, c);
        if (m & 0x10) rect(x, y + 24, 4, 16, c, c, c);
        if (m & 0x20) rect(x, y + 4, 4, 16, c, c, c);
        if (m & 0x40) rect(x + 4, y + 20, 16, 4, c, c, c);
    };
    auto number = [&](int x, int y, u32 v) {  // right-aligned at x
        do {
            x -= 32;
            digit(x, y, v % 10);
            v /= 10;
        } while (v);
    };
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, win_w, win_h);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    const int bw = 600, bx = (1280 - bw) / 2, by = 400;
    rect(bx - 3, by - 3, bw + 6, 30, 0.45f, 0.45f, 0.45f);
    rect(bx, by, bw, 24, 0.08f, 0.08f, 0.08f);
    if (total) rect(bx, by, (int)((u64)bw * done / total), 24, 0.25f, 0.75f, 0.35f);
    number(632, by - 70, done);  // "done / total" above the bar
    for (int k = 0; k < 6; k++) rect(642 + k * 3, by - 30 - k * 7, 4, 8, 0.85f, 0.85f, 0.85f);
    number(704 + 32 * (total >= 10) + 32 * (total >= 100) + 32 * (total >= 1000), by - 70, total);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    eglSwapBuffers(egl_display, egl_surface);
}

// The files of an older list's fragment stages, "was now" for each in stages.old: the first of each text takes its new name, the others go.
// On a thread of its own while the game runs, a file at a time; what is left when it closes, at the next start
void *tidy_card(void *) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3F);
    // (its own copy of the place: the process may go on to another game)
    const std::string dir = cache_dir, path = dir + "/stages.old", list = read_text(path);
    auto file = [&](unsigned long long key) {
        char b[48];
        snprintf(b, sizeof b, "/fs_%016llx.glsl", key);
        return dir + b;
    };
    u32 gone = 0;
    svcSleepThread(20000000000ull);  // (not among the game's first loads)
    for (size_t at = 0; at < list.size();) {
        const size_t end = std::min(list.find('\n', at), list.size());
        unsigned long long was, now;
        const bool ok = sscanf(list.substr(at, end - at).c_str(), "%llx %llx", &was, &now) == 2;
        at = end + 1;
        if (!ok || was == now) continue;
        const std::string from = file(was), to = file(now);
        struct stat st;
        {
            std::lock_guard<std::mutex> lk(tidy_mu);
            if (tidy_stop) return nullptr;
            if (stat(from.c_str(), &st) != 0) continue;
            if (stat(to.c_str(), &st) == 0) gone += remove(from.c_str()) == 0;
            else rename(from.c_str(), to.c_str());
        }
        svcSleepThread(30000000);
    }
    std::lock_guard<std::mutex> lk(tidy_mu);
    if (tidy_stop) return nullptr;
    remove(path.c_str());
    LOG("[gl] %u shader texts that said what another does taken off the card\n", gone);
    return nullptr;
}
// The stages the card's list has. An older list has its fragment stages by their states' keys (f): those get their texts', one line for
// each, and the list is written again.
std::vector<std::pair<char, u64>> card_list_read() {
    const std::string path = cache_dir + "/stages.txt", next = cache_dir + "/stages.new", old = cache_dir + "/stages.old";
    const std::string pairs = cache_dir + "/programs.txt";
    struct stat st;
    if (stat(path.c_str(), &st) != 0) rename(next.c_str(), path.c_str());  // (closed between the two halves of the change below)
    std::vector<std::pair<char, u64>> todo;
    std::vector<u64> by_state;
    std::unordered_set<u64> seen, others;  // (others: the other renderer's)
    auto lines = [](const std::string &text, auto &&each) {
        for (size_t at = 0; at < text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size());
            each(text.substr(at, end - at).c_str());
            at = end + 1;
        }
    };
    auto have = [&](char kind, u64 key) {
        if ((kind == 'v' ? on_card_vs : on_card_fs).insert(key).second) todo.push_back({kind, key});
    };
    lines(read_text(path), [&](const char *l) {
        char kind;
        unsigned long long key;
        if (sscanf(l, "%c %llx", &kind, &key) != 2) return;
        if (kind == 'v' || kind == k_list_fs) have(kind == 'v' ? 'v' : 'f', key);
        else if (kind == k_list_other) others.insert(key);
        else if (kind == 'f' && seen.insert(key).second) by_state.push_back(key);
    });
    // the list of pairs an earlier build kept (pair, vertex, fragment), its shaders' files named as these are
    lines(read_text(pairs), [&](const char *l) {
        unsigned long long pk, v, f;
        if (sscanf(l, "%llx %llx %llx", &pk, &v, &f) != 3) return;
        if (v) have('v', v);
        if (seen.insert(f).second) by_state.push_back(f);
    });
    if (!by_state.empty()) {
        std::string moved;
        char line[64];
        u32 i = 0;
        const size_t before = todo.size();
        for (const u64 was : by_state) {
            loading_screen(i++, (u32)by_state.size());
            u64 now = 0;
            bool other = false;
#ifdef DKGL
            if (const auto n = dk_names[1].find(was); n != dk_names[1].end()) now = n->second;  // (its text's: no need to read it)
#endif
            if (!now) {
                std::string src = shader_text::lean_fs(read_text(stage_path('f', was)));
                if (src.empty()) continue;
                now = fs_text_key(src);
                other = card_text_foreign(src);
            }
            snprintf(line, sizeof line, "%016llx %016llx\n", (unsigned long long)was, (unsigned long long)now);
            moved += line;
            if (other) others.insert(now);
            else have('f', now);
        }
        std::string list;
        for (const auto &[kind, key] : todo) {
            snprintf(line, sizeof line, "%c %016llx\n", kind == 'f' ? k_list_fs : kind, (unsigned long long)key);
            list += line;
        }
        for (const u64 key : others) {
            snprintf(line, sizeof line, "%c %016llx\n", k_list_other, (unsigned long long)key);
            list += line;
        }
        write_text(next, list);
        if (FILE *f = fopen(old.c_str(), "ab")) {
            fwrite(moved.data(), 1, moved.size(), f);
            fclose(f);
        }
        remove(path.c_str());
        rename(next.c_str(), path.c_str());
        remove(pairs.c_str());
#ifdef DKGL
        std::string names;  // (the PC's tools read there which shaders of the pack are this game's)
        lines(read_text(cache_dir + "/dkmap.txt"), [&](const char *l) {
            if (l[0] == 'V') names += l, names += '\n';
        });
        dk_names[1].clear();
        for (const u64 key : on_card_fs) {
            dk_names[1][key] = key;
            snprintf(line, sizeof line, "F%d %016llx %016llx\n", DK_FSHAPE, (unsigned long long)key, (unsigned long long)key);
            names += line;
        }
        write_text(cache_dir + "/dkmap.txt", names);
#endif
        LOG("[gl] the card's list had %zu fragment states: %zu shaders between them\n", by_state.size(), todo.size() - before + others.size());
    }
    if (stat(old.c_str(), &st) == 0) {
        lines(read_text(old), [](const char *l) {
            unsigned long long was, now;
            if (sscanf(l, "%llx %llx", &was, &now) == 2 && was != now) fs_file_was.emplace(now, was);
        });
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64 << 10);
        pthread_t t;
        if (pthread_create(&t, &attr, tidy_card, nullptr) == 0) pthread_detach(t);
        pthread_attr_destroy(&attr);
    }
    return todo;
}

// the GPU thread's first GL work: every stage the last sessions compiled, before the game draws anything
void precompile_from_card() {
#ifdef DKGL
    dk_names_read();
    known_read();
#endif
    fs_keys_read();
    const std::vector<std::pair<char, u64>> todo = card_list_read();
    start_listed = (u32)todo.size();
    {  // whether this driver can hand a linked program back as bytes (glGetProgramBinary): kept on the card, they'd spare the compiling
        GLint formats = 0;
        glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &formats);
        LOG("[gl] program binary formats: %d%s\n", formats, formats ? "" : " (none: every start compiles its shaders again)");
    }
    if (todo.empty()) return;
    if (switch_preload_mode()) {
        preload.assign(todo.begin(), todo.end());
        preload_total = start_listed;
        preload_t0 = armTicksToNs(armGetSystemTick());
        LOG("[gl] %u shaders from the last sessions: made while the game runs, one a frame\n", start_listed);
        return;
    }
    LOG("[gl] making %u shaders from the last sessions before the game starts\n", start_listed);
    const u64 t0 = armTicksToNs(armGetSystemTick());
    eglSwapInterval(egl_display, 0);  // the loading screen doesn't wait for the display
#ifdef DKGL
    dkgl_compile_inline = 1;  // (the bar waits for each: compiled here, not on the compile thread while the game runs, 2-4 fps meanwhile)
#endif
    u32 i = 0, reshaped = 0;
    for (const auto &[kind, key] : todo) {
        loading_screen(i++, start_listed);
        if (k_desktop && kind == 'v' && !switch_gpu_vs_mode()) continue;  // (made when a draw asks)
#ifdef DKGL
        // (by name: game K's 1797 shaders came from the pack in 42 ms, and reading their texts from the card took this loop 20 s more,
        // console, 2026-12-03)
        if (kind == 'v' && dk_loop_keys.count(key)) continue;
        if (made_by_dk_name(kind, key)) {
            start_done++;
            continue;
        }
        if (kind == 'v') {  // its text as an older build kept it, shaped as this one does (a text kept already shaped: made when a draw asks)
            std::string src = read_text(stage_path('v', key));
            if (src.empty() || src.find("{ bool fl") != std::string::npos || src.find("bool far") != std::string::npos ||
                src.find("vs_negi") != std::string::npos)
                continue;
            std::vector<u8> ints;
            src = dk_vertex_glsl(src, ints, nullptr, 0, key);
            if (!src.empty() && stage_for('v', key, src)) start_done++, reshaped++;
            continue;
        }
#endif
        if (made_from_card(kind, key)) start_done++;
    }
#ifdef DKGL
    dkgl_compile_inline = 0;
#endif
    loading_screen(start_listed, start_listed);
    eglSwapInterval(egl_display, switch_vsync() ? 1 : 0);
    start_ms = (armTicksToNs(armGetSystemTick()) - t0) / 1000000;
    LOG("[gl] %u of %u shaders from the last sessions made, in %llu ms (%u vertex programs shaped again from their texts)\n", start_done, start_listed,
        (unsigned long long)start_ms, reshaped);
}

// ---------------------------------------------------------------- render targets
u32 color_bpp(u32 cf) { return cf == 0 ? 4 : cf == 1 ? 3 : 2; }
u32 depth_bpp(u32 df) { return df == 0 ? 2 : df == 2 ? 3 : 4; }

// Internal resolution: every render target is drawn at `res_scale` times the 3DS's size (1 to 5; to 9 on the Switch 2), set by the frontend for handheld and docked
// play (gl_set_scale). Guest memory always holds the 3DS's own size: uploads are scaled up and write-backs down on the GPU (blits).
u32 res_scale = 1;
// the GPU's own way for pictures the game makes into textures (transfer_to_target, padded_texture); off: memory and the CPU, as before
// them (gl_set_effects: the menu's "GPU effects", to compare when something looks wrong)
bool effects_on = true;
bool state_valid;  // set_state's record is what GL has (blits, clears and presenting drop it)
u32 want_handheld = 3, want_docked = 4;  // (gl_set_scale)
u32 wanted_scale() { return appletGetOperationMode() == AppletOperationMode_Console ? want_docked : want_handheld; }
u32 init_scale() { return res_scale = wanted_scale(); }
u32 target_scale() { return wanted_scale(); }

// Dynamic resolution (the menu's, off unless chosen). The images stay at res_scale; where the GPU can't keep up, the top screen's scene is
// drawn into the part of them that a lower scale fills, in steps of a quarter, and is enlarged to all of it when anything but a draw reads
// it. So a change of scale makes nothing again, and nothing but the draws knows of it. The scale is a whole number of quarters (`q` below);
// a target takes a new one only where it holds nothing yet: at its clear.
int dyn_mode;     // 0 off, 1 down to 75% of the resolution chosen, 2 down to 50%
bool dyn_on;      // it is on and can do something here (dyn_step, at each swap)
u32 dyn_q = 4;    // what a scene that begins now is drawn at
u32 draw_q = 4;   // what the draw being made is
u32 dyn_scenes, dyn_enlarged, dyn_depths;  // for the log: scenes begun under the resolution chosen, pictures and depths enlarged

struct Target {
    u32 addr, fmt, w, h, bytes;  // (w, h: the 3DS's size; the texture is res_scale times that)
    bool depth;
    GLuint tex;
    bool synced = false;     // the texture holds what guest memory holds, or newer
    bool gpu_newer = false;  // the texture is newer than guest memory
    u64 hash = 0;            // of guest memory when last synced
    u64 seq = 0;             // when the GPU last wrote it (write-backs go oldest first, so the newest is what memory keeps)
    u64 drawn_frame = 0;     // the VBlank the GPU last wrote it at (write_back_overlapping: one the game has stopped using)
    u64 last_use = 0;
    u64 version = 0;         // any change of what the texture holds (padded_texture's copy follows it)
    GLuint pad_tex = 0;      // the target as a taller texture (padded_texture)
    u32 pad_h = 0, pad_scale = 0, pad_above = 0;
    u64 pad_version = ~0ull;
    GLuint dcol_tex = 0;     // a depth target as the RGBA8 texture its memory reads as (depth_colour_update)
    u32 dcol_scale = 0;
    u64 dcol_version = ~0ull;
    u32 syncs = 0;           // times brought from memory since the last log (ensure_synced)
    bool st_zero = true;     // a depth target with a stencil: all of it 0 (depth_rows_can)
    u64 uid = 0;             // never the same for two targets (the 60 fps option's frames name targets by it)
    u32 in_list = 0;         // the command list that last drew it, and for metal_list_end: how many have since it was last left alone
    u32 lists = 0;
    u64 list_frame = 0;
    // (dynamic resolution)
    u32 q = 0;               // quarters of the 3DS's size its picture is at (0: all of the texture, res_scale * 4)
    bool blank = false;      // all of it one value since its clear: at any scale
    bool fresh = false;      // cleared, or a screen has had it, and nothing drawn since: a picture begins
    bool scene = false;      // what is being drawn into it is a top screen's scene
    u32 pass_n = 0, depth_last = 0, depth_end = 0;  // the scene's draws, the last of them that used the depth, and the scene before's
    u32 dear = 0;            // a depth: grows with each time it was made another size
    u32 flat_miss = 0;       // times a draw with depth came after the ones taken for what goes over the scene
    GLuint alt_tex = 0;      // the texture its picture is enlarged into, changed for its own
};
u64 write_seq, target_uses, target_uids;
std::vector<std::unique_ptr<Target>> targets;
std::unordered_map<u64, GLuint> fbos;  // by (colour target, depth target)
std::vector<u32> pixels;               // staging for uploads and write-backs

bool overlaps(u32 a, u32 an, u32 b, u32 bn) { return a < b + bn && b < a + an; }

u32 writebacks, uploads, fills_on_gpu;  // for the log
// time on the GPU thread, for the log: batches handed to GL, texture uploads, presenting, and the wait in eglSwapBuffers
u64 flush_ns, tex_upload_ns, present_ns, swap_ns;
u64 draw_sub_ns[3];   // and its third part's: the pipeline, the state, the textures
u64 draw_part_ns[4];  // gl_draw's time by part: vertices and target, uniforms, pipeline with state and textures, the draw call
u64 hw_draws, hw_verts, hw_fallbacks;
u64 hw_sent_bytes, hw_same_bytes;  // for the log: vertices copied for the GPU, and those a draw of the same list had already sent
// What the draws of one command list have sent the GPU. A field of flowers is one model drawn a hundred times over, and a map's pieces are
// a few triangles each of one big array: every draw used to copy all the vertices between its lowest and its highest, 700 for a handful of
// triangles, twice (into a vector, then into the ring): most of the GPU thread's time, and a 30 fps game at 20 on a Switch (2026-12-20).
// Within a list the memory can't change under the draws (a 3DS's own GPU reads it at any time meanwhile); the next list looks again. And
// the bytes stay put while the ring is in the same segment (ring_epoch).
struct SentArray {
    u32 serial = 0, epoch = 0, addr = 0, stride = 0, bytes = 0, off = 0;
} sent_arrays[1024];
struct SentIndices {
    u32 serial = 0, epoch = ~0u, addr = 0, count = 0, u16s = 0, minv = 0, maxv = 0, off = 0;
} sent_indices[1024];
u32 sent_slot(u32 addr, u32 n) { return ((addr >> 1) * 2654435761u ^ n * 40503u * 65537u) >> 22; }
u32 wb_reads, wb_prewrites, up_definite, up_maybe, gpu_copies;  // write-backs because the CPU reads / partly overwrites; targets the CPU wrote  // draws with the vertex program on the GPU (gl_draw), and ones it left to the CPU
size_t vp_count;                       // vertex shaders made
inline u64 now_ns() { return armTicksToNs(armGetSystemTick()); }

// a texture of the 3DS's size, for a scaled one's trips to and from guest memory: kept by kind and size
GLuint native_tex(bool depth, u32 w, u32 h) {
    static std::unordered_map<u64, GLuint> cache;
    const u64 key = (u64)depth << 63 | (u64)w << 32 | h;
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    if (depth) glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, w, h, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    return cache[key] = t;
}

// After a linear blit that enlarged w x h pixels from (0, y0) to W x H, the framebuffers still bound: its outermost pixels again, from the
// source's own alone. The blit reads between pixels, and at the edges the next one isn't of the picture. (A source one pixel wide for a
// destination one wide is read at its middle.)
void blit_edges(GLint y0, GLint w, GLint h, GLint W, GLint H) {
    if (W <= w || H <= h) return;
    glBlitFramebuffer(w - 1, y0, w, y0 + h, W - 1, 0, W, H, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    for (int first = y0 > 0 ? 0 : 1; first < 2; first++) {
        const GLint sy = first ? y0 + h - 1 : y0, dy = first ? H - 1 : 0;
        glBlitFramebuffer(0, sy, w, sy + 1, 0, dy, W, dy + 1, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBlitFramebuffer(w - 1, sy, w, sy + 1, W - 1, dy, W, dy + 1, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    }
}

// a blit from one texture to another, of colour or of depth and stencil (which only goes nearest; the stencil only if it holds one:
// deko3d's is nine draws)
void blit_tex(GLuint from, u32 fw, u32 fh, GLuint to, u32 tw, u32 th, bool depth, bool linear, bool stencil = true, bool edges = false) {
    state_valid = pipe_valid = false;
    static GLuint rf, df;
    if (!rf) glGenFramebuffers(1, &rf), glGenFramebuffers(1, &df);
    const GLenum at = depth ? GL_DEPTH_STENCIL_ATTACHMENT : GL_COLOR_ATTACHMENT0, other = depth ? GL_COLOR_ATTACHMENT0 : GL_DEPTH_STENCIL_ATTACHMENT;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rf);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, other, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, at, GL_TEXTURE_2D, from, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, df);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, other, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, at, GL_TEXTURE_2D, to, 0);
    if (!depth) {
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
    } else {
        glReadBuffer(GL_NONE);
        glDrawBuffer(GL_NONE);
    }
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    glBlitFramebuffer(0, 0, fw, fh, 0, 0, tw, th, !depth ? GL_COLOR_BUFFER_BIT : stencil ? GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT : GL_DEPTH_BUFFER_BIT,
                      depth || !linear ? GL_NEAREST : GL_LINEAR);
    if (edges) blit_edges(0, fw, fh, tw, th);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDrawBuffer(GL_BACK);
}

u32 full_q() { return res_scale * 4; }
u32 q_of(const Target &t) { return t.q ? t.q : full_q(); }
// t's picture at another scale: into its other texture, which takes the place of its own
void set_q(Target &t, u32 q) {
    const u32 from = q_of(t), full = full_q();
    if (q == full) q = 0;
    if (t.blank || from == (q ? q : full)) {
        t.q = q;
        return;
    }
    if (!t.alt_tex) {
        GLint unit;  // (as padded_texture: a unit no draw uses, the draw's own bindings stay)
        glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        glGenTextures(1, &t.alt_tex);
        glActiveTexture(GL_TEXTURE11);
        glBindTexture(GL_TEXTURE_2D, t.alt_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        if (t.depth) glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, t.w * res_scale, t.h * res_scale, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
        else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w * res_scale, t.h * res_scale, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        if (!t.depth && (t.fmt == 1 || t.fmt == 3)) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);  // (sample_alpha_as_one)
        glActiveTexture((GLenum)unit);
    }
    const u32 to = q ? q : full;
    const bool stencil = t.depth && t.fmt == 3;
    if (stencil && t.st_zero) {  // (its stencil is all 0: a clear, where copying it is a draw a bit)
        static GLuint cf;
        if (!cf) glGenFramebuffers(1, &cf);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, cf);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, t.alt_tex, 0);
        glDrawBuffer(GL_NONE);
        glDisable(GL_SCISSOR_TEST);
        glDepthMask(GL_TRUE);
        glStencilMask(0xff);
        glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 0);
    }
    blit_tex(t.tex, t.w * from / 4, t.h * from / 4, t.alt_tex, t.w * to / 4, t.h * to / 4, t.depth, true, stencil && !t.st_zero, !t.depth && t.q);
    std::swap(t.tex, t.alt_tex);
    const GLenum at = t.depth ? GL_DEPTH_STENCIL_ATTACHMENT : GL_COLOR_ATTACHMENT0;
    const u32 self = (u32)(uintptr_t)&t;
    for (auto &kv : fbos)
        if (self == (u32)(t.depth ? kv.first : kv.first >> 32)) {
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, kv.second);
            glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, at, GL_TEXTURE_2D, t.tex, 0);
        }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    t.q = q;
    t.version++;
    (t.depth ? dyn_depths : dyn_enlarged)++;
}
// before anything but a draw reads or writes part of t: its picture on all of its texture
inline void whole(Target &t) {
    if (t.q) set_q(t, full_q());
}
// (all of t is about to be replaced)
inline void replaced(Target &t) { t.q = 0, t.blank = false; }

// The scale of a draw into c and d (dyn_on). d is let go of where the draw makes no use of it (depth_used: it tests, writes or has a stencil).
// The scene is what comes up to the last draw that used the depth in the scene before; what is drawn flat over it after that, the game's
// texts and figures, goes at the resolution chosen, over the scene enlarged. A picture begins at a clear, or once a screen has had the last
// one: a game draws both screens' into one target with no clear at all, the lower one flat, then the top one's scene and what goes over it
// (what the target holds is then made smaller first: most of the time nothing of it is left to be seen, but it can't be known).
u32 dyn_draw(Target *c, Target *&d, const DrawState &ds, bool depth_used) {
    // (a depth with something in it made another size is a pass over all of it: a target that asks for that often stays whole for a while)
    const auto depth_to = [&](u32 q) {
        if (!d->blank && q_of(*d) != q) d->dear = std::min(d->dear + 60, 900u);
        set_q(*d, q);
    };
    if (c->fresh) {
        // (the top screen's, 400 long; the lower one's is flat most of the time, and small)
        const bool top = c->h >= 400 && ds.vp_hh * 2 > 320 && !((c->w | c->h) & 3) && !(d && d->dear >= 240);
        // Begun by a background put over whatever was there, its depth with it, and no clear of either: some games' way. Nothing
        // of what they hold is kept, so there is nothing to make another size (a pass over each, a frame).
        if (top && d && ds.depth_write && (!ds.depth_test || ds.depth_func == 1) && !ds.alpha_test && ds.scissor_mode != 1) {
            if (ds.color_write && ds.color_mask == 0xffffffffu && (ds.blend ? ds.sf_rgb == 1 && ds.sf_a == 1 && !ds.df_rgb && !ds.df_a && !ds.eq_rgb && !ds.eq_a
                                                                            : ds.logic_op == 3))
                c->q = 0, c->blank = true;
            if (d->fmt != 3 || (ds.stencil ? ds.st_func == 1 && ds.st_zpass <= 2 && ds.st_zpass && ds.st_mask_w == 0xff : d->st_zero)) d->q = 0, d->blank = true;
        }
        if (d && d->dear) d->dear--;
        set_q(*c, top ? dyn_q : full_q());
        if (top) {
            if (c->flat_miss) c->flat_miss--;
            c->depth_end = c->depth_last, c->depth_last = c->pass_n = 0;
            if (c->q) dyn_scenes++;
        }
        c->scene = top, c->fresh = false;
    }
    if (d && c->q != d->q) {
        if (!depth_used) d = nullptr;
        else {
            // (the depth again after what was taken for the last of it)
            if (c->scene && c->pass_n && !c->q && dyn_q != full_q()) c->flat_miss = std::min(c->flat_miss + 240, 600u);
            depth_to(q_of(*c));
        }
    }
    if (c->scene) {
        const u32 n = ++c->pass_n;
        if (d && depth_used) c->depth_last = n;
        else if (c->q && c->depth_end && n > c->depth_end && c->flat_miss < 120) d = nullptr, whole(*c);
    }
    return q_of(*c);
}

void upload(Target &t) {
    u8 *mem = pptr(t.addr);
    if (!mem) return;
    replaced(t);
    pixels.resize((size_t)t.w * t.h);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    if (!t.depth) {
        const u32 pf = cbuf_to_pixfmt(t.fmt), bpp = color_bpp(t.fmt);
        if (t.fmt == 0) {  // RGBA8, the usual one: A, B, G, R in memory, a byte swap of GL's R, G, B, A
            for (u32 y = 0; y < t.h; y++)
                for (u32 x = 0; x < t.w; x++) {
                    u32 v;
                    memcpy(&v, mem + tiled_offset(x, t.h - 1 - y, t.w, 4), 4);
                    pixels[y * t.w + x] = __builtin_bswap32(v);
                }
        } else {
            for (u32 y = 0; y < t.h; y++)
                for (u32 x = 0; x < t.w; x++) pixels[y * t.w + x] = decode_pixel(pf, mem + tiled_offset(x, t.h - 1 - y, t.w, bpp));
        }
        if (res_scale > 1) glBindTexture(GL_TEXTURE_2D, native_tex(false, t.w, t.h));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        if (res_scale > 1) blit_tex(native_tex(false, t.w, t.h), t.w, t.h, t.tex, t.w * res_scale, t.h * res_scale, false, false);
    } else {
        const u32 bpp = depth_bpp(t.fmt);
        u32 st_any = 0;
        for (u32 y = 0; y < t.h; y++)
            for (u32 x = 0; x < t.w; x++) {
                const u8 *p = mem + tiled_offset(x, t.h - 1 - y, t.w, bpp);
                u32 d24, s = 0;
                if (t.fmt == 0) {
                    const u32 d16 = p[0] | p[1] << 8;
                    d24 = d16 << 8 | d16 >> 8;
                } else {
                    d24 = p[0] | p[1] << 8 | p[2] << 16;
                    if (t.fmt == 3) s = p[3];
                }
                st_any |= s;
                pixels[y * t.w + x] = d24 << 8 | s;
            }
        t.st_zero = !st_any;
        if (res_scale > 1) glBindTexture(GL_TEXTURE_2D, native_tex(true, t.w, t.h));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, pixels.data());
        if (res_scale > 1) blit_tex(native_tex(true, t.w, t.h), t.w, t.h, t.tex, t.w * res_scale, t.h * res_scale, true, false, t.fmt == 3);
    }
    t.synced = true;
    t.gpu_newer = false;
    t.hash = hash_bytes(mem, t.bytes);
    t.version++;
    uploads++;
}

void write_back(Target &t) {
    u8 *mem = pptr(t.addr);
    if (!mem || !gl_ready) return;
    whole(t);
    pixels.resize((size_t)t.w * t.h);
    // at the 3DS's size first, when the target is drawn larger: a sample a pixel, as the 3DS's own pixel centres
    GLuint src = t.tex;
    if (res_scale > 1) {
        src = native_tex(t.depth, t.w, t.h);
        blit_tex(t.tex, t.w * res_scale, t.h * res_scale, src, t.w, t.h, t.depth, false, t.fmt == 3);
    }
    // read through an FBO of its own
    static GLuint rfbo;
    if (!rfbo) glGenFramebuffers(1, &rfbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rfbo);
    if (!t.depth) {
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src, 0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        const u32 pf = cbuf_to_pixfmt(t.fmt), bpp = color_bpp(t.fmt);
        if (t.fmt == 0) {
            for (u32 y = 0; y < t.h; y++)
                for (u32 x = 0; x < t.w; x++) {
                    const u32 v = __builtin_bswap32(pixels[y * t.w + x]);
                    memcpy(mem + tiled_offset(x, t.h - 1 - y, t.w, 4), &v, 4);
                }
        } else {
            for (u32 y = 0; y < t.h; y++)
                for (u32 x = 0; x < t.w; x++) encode_pixel(pf, pixels[y * t.w + x], mem + tiled_offset(x, t.h - 1 - y, t.w, bpp));
        }
    } else {
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, src, 0);
        glReadBuffer(GL_NONE);
        glReadPixels(0, 0, t.w, t.h, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, pixels.data());
        const u32 bpp = depth_bpp(t.fmt);
        for (u32 y = 0; y < t.h; y++)
            for (u32 x = 0; x < t.w; x++) {
                const u32 v = pixels[y * t.w + x], d24 = v >> 8, s = v & 255;
                u8 *p = mem + tiled_offset(x, t.h - 1 - y, t.w, bpp);
                if (t.fmt == 0) {
                    const u32 d16 = d24 >> 8;
                    p[0] = (u8)d16, p[1] = (u8)(d16 >> 8);
                } else {
                    p[0] = (u8)d24, p[1] = (u8)(d24 >> 8), p[2] = (u8)(d24 >> 16);
                    if (t.fmt == 3) p[3] = (u8)s;
                }
            }
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    t.gpu_newer = false;
    t.hash = hash_bytes(mem, t.bytes);
    writebacks++;
}

// Targets over the same memory at other sizes or formats ("aliases": game Z3 draws one depth buffer at four sizes a frame, a blur's steps) are
// kept side by side. Each change of size was a write-back (glReadPixels, the GPU drained), a new texture and an upload (log, 2026-11-21:
// 250 write-backs and 500 uploads in 10 s, the GL thread 74% busy at 8 fps), and the game clears each one before it draws anyway. Now
// memory is brought up to date only when something needs it, from every target over it that's newer than memory, the one the GPU wrote
// longest ago first, so what the newest holds is what memory keeps. A target drawn to makes its aliases out of date (synced false),
// and they come back from memory, after that write-back, if they're drawn to again.
bool same_memory(const Target &a, const Target &b) { return &a != &b && a.depth == b.depth && overlaps(a.addr, a.bytes, b.addr, b.bytes); }

u32 wb_dropped;  // targets not written back: the game's own bytes in their memory since (below)
u32 write_back_overlapping(u32 addr, u32 bytes) {
    std::vector<Target *> group;
    for (auto &t : targets)
        if (t->gpu_newer && overlaps(t->addr, t->bytes, addr, bytes)) group.push_back(t.get());
    if (group.empty()) return 0;
    for (size_t i = 0; i < group.size(); i++)  // and what's newer over those (written back after them, as it was drawn after them)
        for (auto &t : targets)
            if (t->gpu_newer && same_memory(*t, *group[i]) && std::find(group.begin(), group.end(), t.get()) == group.end()) group.push_back(t.get());
    // A target the game stopped using long ago, whose memory has other bytes now than when it was last in step with it: the game freed
    // that memory and put something else there, and a write-back this late would go over it. A 3DS's GPU writes memory when it draws, so
    // what the CPU writes there afterwards stays; here the pixels wait in the texture until something over that memory is drawn or read.
    // game M1 draws each Mii's 64x64 icon straight into a buffer from its heap, and allocates the Mii's copy and its list node
    // right after that buffer (its code at 002651cc; three icons' buffers lay 0x2080 apart). After its third level the next icon's buffer
    // lay 0x1e00 under one drawn 1579 VBlanks before, so those 0x80 bytes after it were inside the old icon's memory, and the old icon
    // was written back as the new one was first drawn. The game's loop over that list (001c7424) then went round for ever with no frame
    // after it, as it does once a node's next pointer reads 0 (address 0 reads as zeros here, where a 3DS stops the game). Console logs,
    // 2026-12-08: both freezes come right after "before 23315800 64x64 is drawn: colour target 23317600 64x64 format 2 written back";
    // the node's bytes themselves were not read back (no memory dump of a freeze yet). Such a target's pixels are dropped instead.
    // Asked before any of the group is written, as each write-back changes the memory under the others. Not asked of one drawn in the
    // last 2 s (the aliases a game draws every frame, and the tiles peek_target puts in memory without the hash), nor of one never
    // brought from memory (hash 0: made by a fill).
    for (auto it = group.begin(); it != group.end();) {
        Target *t = *it;
        const u8 *mem = pptr(t->addr);
        if (!mem || !t->hash || t->drawn_frame + 120 >= g_frame || hash_bytes(mem, t->bytes) == t->hash) {
            ++it;
            continue;
        }
        static u32 told;
        if (told < 16) {
            told++;
            LOG("[gl] %s target %08x %ux%u format %u not written back: last drawn %llu VBlanks ago, and its memory has changed since (the "
                "game's own bytes are there now)\n", t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt,
                (unsigned long long)(g_frame - t->drawn_frame));
        }
        t->gpu_newer = t->synced = false;  // (from memory, if it's ever drawn to again)
        wb_dropped++;
        it = group.erase(it);
    }
    std::sort(group.begin(), group.end(), [](const Target *a, const Target *b) { return a->seq < b->seq; });
    for (Target *t : group) write_back(*t);
    return (u32)group.size();
}

// A read of a few bytes of a target. A game copies 32 bytes of its depth buffer out several times a frame in its battles, with draws
// in between: each was the whole target read from the GPU, converted and hashed, 1415 times in 10 s, and the battles at 20 fps where
// the map ran at 60 (console log, 2026-12-05). Only the 8x8 tiles those bytes are in are read and put in memory; the target stays
// newer than memory, as the rest of it still is. False: not such a read (the whole write-back, as before).
// Another game copies 0x100 bytes of its depth buffer out a dozen times after each pass of its races, at a dozen places, with nothing
// drawn in between. Each was a read of its own: with deko3d the whole depth image made into bytes and the GPU waited for, once a tile,
// and the whole image brought to 1x first above 1x; a Switch 1 at its stock clocks spent 18 ms of GPU thread a frame where the draws
// took 6, and the races ran at 30 (console log, 2026-12-09). A target of up to 512x512 is now read whole, once for each state of it
// (its texture and version), and the tiles of the later reads come from that copy (wb_peek_gpu counts the reads that went to the GPU).
u32 wb_peeks, wb_peek_gpu;
u64 wb_peek_ns;
bool peek_target(u32 addr, u32 bytes) {
    Target *only = nullptr;
    for (auto &t : targets)
        if (t->gpu_newer && overlaps(t->addr, t->bytes, addr, bytes)) {
            if (only) return false;
            only = t.get();
        }
    if (!only) return false;
    Target &t = *only;
    for (auto &o : targets)
        if (o->gpu_newer && same_memory(*o, t)) return false;  // (other sizes of it are newer too: all of them, in their order)
    u8 *mem = pptr(t.addr);
    if (!mem || !gl_ready || (t.w & 7) || (t.h & 7)) return false;
    // The same question write_back_overlapping asks before a whole write-back, which these tiles went round: a target the game stopped
    // using, whose memory holds the game's own bytes now, is dropped, not put over them. A kart racer draws each kart's shadow into a
    // 128x128 target from its scene heap; a race later that heap had a small model file where one of them was, and the model's own
    // picture, 0x184 bytes at the file's end, was read as a texture: four tiles of the old target, 0x200 bytes of zeros, went over the
    // end of the file and the 0x7c bytes after it, which held the name of the object that read the file. The scene's end called that
    // name's destructor through a table read as 0: "jump to 00000000 (lr=00529bfc)", four times in an afternoon (console, 2026-12-10).
    if (t.hash && t.drawn_frame + 120 < g_frame && hash_bytes(mem, t.bytes) != t.hash) {
        static u32 told;
        if (told < 16) {
            told++;
            LOG("[gl] %s target %08x %ux%u format %u: its tiles not put in memory for a read of %08x+%x: last drawn %llu VBlanks ago, and "
                "its memory has changed since (the game's own bytes are there now)\n", t.depth ? "depth" : "colour", t.addr, t.w, t.h, t.fmt,
                addr, bytes, (unsigned long long)(g_frame - t.drawn_frame));
        }
        t.gpu_newer = t.synced = false;  // (from memory, if it's ever drawn to again)
        wb_dropped++;
        return true;
    }
    const u32 bpp = t.depth ? depth_bpp(t.fmt) : color_bpp(t.fmt), tile = 64 * bpp;
    const u32 from = addr > t.addr ? addr - t.addr : 0, to = std::min(addr + bytes, t.addr + t.bytes) - t.addr;
    const u32 first = from / tile, last = (to - 1) / tile;
    if (last - first >= 4) return false;
    whole(t);
    // (the same tiles asked for again with nothing drawn since are in memory already)
    static struct {
        GLuint tex;
        u64 version;
        u32 first, last;
    } seen[4];
    static u32 seen_at;
    for (const auto &s : seen)
        if (s.tex == t.tex && s.version == t.version && s.first <= first && s.last >= last) return true;
    seen[seen_at++ & 3] = {t.tex, t.version, first, last};

    // the whole target as the GPU has it now, at 1x, rows as GL has them (up to 512x512: 1 MB)
    static struct {
        GLuint tex;
        u64 version;
        u32 w, h;
        bool depth;
        std::vector<u32> px;
    } whole;
    const bool all = t.w * t.h <= 512u * 512;
    const bool have = all && whole.tex == t.tex && whole.version == t.version && whole.w == t.w && whole.h == t.h && whole.depth == t.depth;
    if (!have) {
        const u64 t0 = now_ns();
        GLuint src = t.tex;
        if (res_scale > 1) {
            src = native_tex(t.depth, t.w, t.h);
            blit_tex(t.tex, t.w * res_scale, t.h * res_scale, src, t.w, t.h, t.depth, false, t.fmt == 3);
        }
        static GLuint rfbo;
        if (!rfbo) glGenFramebuffers(1, &rfbo);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rfbo);
        if (!t.depth) {
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src, 0);
            glReadBuffer(GL_COLOR_ATTACHMENT0);
        } else {
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, src, 0);
            glReadBuffer(GL_NONE);
        }
        if (all) {
            whole.px.resize((size_t)t.w * t.h);
            if (!t.depth) glReadPixels(0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, whole.px.data());
            else glReadPixels(0, 0, t.w, t.h, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, whole.px.data());
            whole.tex = t.tex, whole.version = t.version, whole.w = t.w, whole.h = t.h, whole.depth = t.depth;
            wb_peek_gpu++;
            wb_peek_ns += now_ns() - t0;
        }
    }
    const u32 pf = cbuf_to_pixfmt(t.fmt);
    for (u32 i = first; i <= last; i++) {
        // tile i of memory: 8 columns from x0, the 8 rows that end ty0 rows from the top of the 3DS's picture (GL's rows go up)
        const u32 x0 = i % (t.w / 8) * 8, ty0 = i / (t.w / 8) * 8, gy0 = t.h - 8 - ty0;
        u32 px[64];
        if (all) {
            for (u32 gy = 0; gy < 8; gy++) memcpy(px + gy * 8, &whole.px[(size_t)(gy0 + gy) * t.w + x0], 32);
        } else {
            const u64 t0 = now_ns();
            if (!t.depth) glReadPixels(x0, gy0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, px);
            else glReadPixels(x0, gy0, 8, 8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, px);
            wb_peek_gpu++;
            wb_peek_ns += now_ns() - t0;
        }
        for (u32 gy = 0; gy < 8; gy++)
            for (u32 gx = 0; gx < 8; gx++) {
                const u32 v = px[gy * 8 + gx];
                u8 *p = mem + tiled_offset(x0 + gx, t.h - 1 - (gy0 + gy), t.w, bpp);
                if (!t.depth) {
                    if (t.fmt == 0) {
                        const u32 c = __builtin_bswap32(v);
                        memcpy(p, &c, 4);
                    } else {
                        encode_pixel(pf, v, p);
                    }
                } else {
                    const u32 d24 = v >> 8;
                    if (t.fmt == 0) {
                        p[0] = (u8)(d24 >> 8), p[1] = (u8)(d24 >> 16);
                    } else {
                        p[0] = (u8)d24, p[1] = (u8)(d24 >> 8), p[2] = (u8)(d24 >> 16);
                        if (t.fmt == 3) p[3] = (u8)v;
                    }
                }
            }
    }
    if (!have) glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    // (memory as these tiles leave it is what the question above, and write_back_overlapping's, compare with later: without this the
    // tiles themselves read as the game's bytes, and a target read this way and left alone for 2 s lost its pixels at the next read)
    t.hash = hash_bytes(mem, t.bytes);
    return true;
}

// the GPU wrote t: newer than memory, and its aliases out of date
void mark_drawn(Target *t) {
    t->version++;
    t->blank = false;
    t->in_list = list_serial;
    t->gpu_newer = true;
    t->seq = ++write_seq;
    t->drawn_frame = g_frame;
    for (auto &o : targets)
        if (same_memory(*o, *t)) o->synced = false;
}

// What a colour target holds newer than memory, into another over the same memory, on the GPU: each of the destination's pixels from
// the source's place for its 8x8 tile of memory (shader_text.h's alias_fs); the destination's pixels outside the source are left.
// A game's glow is drawn through five targets in one piece of memory, 256x128 and its halves and quarters, each drawn once a frame:
// each was the others read from the GPU into memory (the GPU drained each time) and an upload, 1600 to 2600 times in 10 s, 5 to 7 s
// of those 10 in write-backs, its fights at 33 to 50 fps with the glow on the screen and 60 without (console log, 2026-12-05).
// False: not two colour targets of one format whose tiles line up (the write-back and upload, as before).
bool alias_can(const Target &src, const Target &dst) {
    if (src.depth || dst.depth || src.fmt != dst.fmt || ((src.w | dst.w | src.h | dst.h) & 7)) return false;
    const u32 tile = 64 * color_bpp(src.fmt);
    return ((s64)dst.addr - (s64)src.addr) % (s64)tile == 0;
}
u32 alias_blits;
void alias_blit(Target &src, Target &dst);  // below, by the presenting shaders

// The same for two depth targets of one width and format, whole rows of tiles apart: the rows both have are the same rows of memory. A
// game draws a 256x256 picture over the first rows of its 256x400 depth buffer every frame of its battles, with the big one's passes
// before and after it: two trips through memory a frame, each the GPU drained, and with deko3d a depth image filled by ten draws four
// times over: 23 to 26 fps where it runs at 30 (console log, 2026-12-16).
// (One with a stencil only where neither has anything in it: deko3d has no way to copy part of one but a draw a bit.)
bool depth_rows_can(const Target &src, const Target &dst) {
    if (!src.depth || !dst.depth || src.fmt != dst.fmt || src.w != dst.w || ((src.w | src.h | dst.h) & 7)) return false;
    if (src.fmt == 3 && (!src.st_zero || !dst.st_zero)) return false;
    return ((s64)dst.addr - (s64)src.addr) % (s64)(src.w * 8 * depth_bpp(src.fmt)) == 0;
}
u32 depth_row_blits;
void depth_rows_blit(Target &src, Target &dst) {
    const s64 off = ((s64)dst.addr - (s64)src.addr) / (s64)(src.w * depth_bpp(src.fmt));  // the source's row where the destination starts
    const s64 r0 = std::max<s64>(0, off), r1 = std::min<s64>(src.h, off + dst.h);
    if (r1 <= r0) return;
    whole(src), whole(dst);
    dst.blank = false;
    state_valid = pipe_valid = false;
    static GLuint rf, df;
    if (!rf) glGenFramebuffers(1, &rf), glGenFramebuffers(1, &df);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rf);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, src.tex, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, df);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, dst.tex, 0);
    glReadBuffer(GL_NONE);
    glDrawBuffer(GL_NONE);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    glStencilMask(0xff);
    const GLint S = (GLint)res_scale, W = (GLint)src.w * S;  // (memory's rows go down, GL's up)
    glBlitFramebuffer(0, (GLint)(src.h - r1) * S, W, (GLint)(src.h - r0) * S, 0, (GLint)(dst.h - (r1 - off)) * S, W, (GLint)(dst.h - (r0 - off)) * S,
                      GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDrawBuffer(GL_BACK);
    depth_row_blits++;
    check_gl("rows of a depth target from another over the same memory");
}

// The targets with pixels newer than t's over its memory, oldest first. True: t can have them on the GPU (or there are none, and memory
// is as new as anything), with no target written back.
bool sync_sources(const Target *t, std::vector<Target *> &newer) {
    newer.clear();
    bool can = true;
    for (auto &o : targets) {
        if (o.get() == t || !o->gpu_newer || !overlaps(o->addr, o->bytes, t->addr, t->bytes)) continue;
        if (t->gpu_newer && o->seq < t->seq) continue;  // (what t holds was drawn over it)
        can = can && (t->depth ? depth_rows_can(*o, *t) : alias_can(*o, *t));
        newer.push_back(o.get());
    }
    std::sort(newer.begin(), newer.end(), [](const Target *a, const Target *b) { return a->seq < b->seq; });
    return can && (effects_on || newer.empty());
}
// t can be brought up to date without waiting for the GPU
bool syncs_on_gpu(const Target *t) {
    if (t->synced) return true;
    std::vector<Target *> newer;
    return sync_sources(t, newer) && !(newer.empty() && t->gpu_newer);
}

// t holding what memory holds, before it's drawn to
u64 sync_wb_ns, sync_up_ns, sync_count, prep_depth_ns;  // (the "vertices and target" part, split: game B's menus, 627 us a draw, 2026-12-03)
void ensure_synced(Target *t) {
    if (t->synced) return;
    const u64 s0 = now_ns();
    {
        // every target with newer pixels over it one whose tiles (a depth one's rows) line up with its own: theirs on the GPU, nothing
        // through memory. Its own pixels, when they are newer than memory, stay under what was drawn after them; otherwise memory's come
        // first, unless one of the others has all of it.
        std::vector<Target *> newer;
        if (sync_sources(t, newer) && !newer.empty()) {
            size_t from = 0;
            bool whole = false;
            for (size_t i = 0; i < newer.size(); i++)
                if (newer[i]->addr <= t->addr && newer[i]->addr + newer[i]->bytes >= t->addr + t->bytes) from = i, whole = true;
            if (!t->gpu_newer && !whole) upload(*t);
            for (size_t i = from; i < newer.size(); i++)
                if (t->depth) depth_rows_blit(*newer[i], *t);
                else alias_blit(*newer[i], *t);
            t->synced = true;
            t->version++;
            static std::vector<u64> said;
            const u64 key = (u64)t->addr << 32 | t->w << 20 | t->h << 8 | t->fmt;
            if (said.size() < 16 && std::find(said.begin(), said.end(), key) == said.end()) {
                said.push_back(key);
                LOG("[gl] %s target %08x %ux%u format %u brought up to date on the GPU from %zu targets over its memory\n", t->depth ? "depth" : "colour",
                    t->addr, t->w, t->h, t->fmt, newer.size());
            }
            sync_up_ns += now_ns() - s0;
            return;
        }
    }
    {
        static u32 told;
        if (told < 16)
            for (auto &o : targets)
                if (o->gpu_newer && overlaps(o->addr, o->bytes, t->addr, t->bytes) && told < 16) {
                    told++;
                    LOG("[gl] before %08x %ux%u is drawn: %s target %08x %ux%u format %u written back\n", t->addr, t->w, t->h, o->depth ? "depth" : "colour",
                        o->addr, o->w, o->h, o->fmt);
                }
    }
    const u32 n = write_back_overlapping(t->addr, t->bytes);  // its aliases' newer pixels (and its own), in memory first
    const u64 s1 = now_ns();
    upload(*t);
    t->syncs++;
    sync_wb_ns += s1 - s0, sync_up_ns += now_ns() - s1, sync_count++;
    static std::vector<u64> seen;
    const u64 key = (u64)t->addr << 32 | t->w << 20 | t->h << 8 | t->fmt << 1 | t->depth;
    if (seen.size() < 16 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
        seen.push_back(key);
        LOG("[gl] %s target %08x %ux%u format %u from memory, after %u write-backs\n", t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt, n);
    }
}

void drop_target(size_t i) {
    Target &o = *targets[i];
    for (auto it = fbos.begin(); it != fbos.end();) {
        const u32 c = (u32)(it->first >> 32), d = (u32)it->first;
        if (c == (u32)(uintptr_t)&o || d == (u32)(uintptr_t)&o) {
            glDeleteFramebuffers(1, &it->second);
            it = fbos.erase(it);
        } else {
            ++it;
        }
    }
    glDeleteTextures(1, &o.tex);
    if (o.alt_tex) glDeleteTextures(1, &o.alt_tex);
    if (o.pad_tex) glDeleteTextures(1, &o.pad_tex);
    if (o.dcol_tex) glDeleteTextures(1, &o.dcol_tex);
    targets.erase(targets.begin() + i);
}

// A colour buffer with no alpha (RGB8, RGB565) gives 1 for it when a game samples it as a texture; ours are RGBA8 and keep what the
// draws left in the fourth channel. A game that keeps the scene behind a menu in such a buffer and draws it blended by its alpha
// showed the other screen's picture through it, left in the target from the frame before.
static void sample_alpha_as_one(u32 fmt) {
    if (fmt == 1 || fmt == 3) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
}

Target *get_target(u32 addr, u32 w, u32 h, u32 fmt, bool depth) {
    for (auto &t : targets)
        if (t->addr == addr && t->w == w && t->h == h && t->fmt == fmt && t->depth == depth) {
            t->last_use = ++target_uses;
            return t.get();
        }
    const u32 bytes = w * h * (depth ? depth_bpp(fmt) : color_bpp(fmt));
    // a new alias: at most 8 over the same memory, the one used longest ago dropped (to memory first if it's newer)
    for (;;) {
        size_t n = 0, lru = SIZE_MAX;
        for (size_t i = 0; i < targets.size(); i++) {
            const Target &o = *targets[i];
            if (o.depth != depth || !overlaps(o.addr, o.bytes, addr, bytes)) continue;
            n++;
            if (lru == SIZE_MAX || o.last_use < targets[lru]->last_use) lru = i;
        }
        if (n < 8) break;
        if (targets[lru]->gpu_newer) write_back_overlapping(targets[lru]->addr, targets[lru]->bytes);
        drop_target(lru);
    }
    auto t = std::make_unique<Target>();
    t->last_use = ++target_uses;
    t->uid = ++target_uids;
    t->addr = addr, t->w = w, t->h = h, t->fmt = fmt, t->depth = depth, t->bytes = bytes;
    glGenTextures(1, &t->tex);
    glBindTexture(GL_TEXTURE_2D, t->tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    if (depth) glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, w * res_scale, h * res_scale, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w * res_scale, h * res_scale, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    if (!depth) sample_alpha_as_one(fmt);
    LOG("[gl] %s target %08x %ux%u format %u, at %ux\n", depth ? "depth" : "colour", addr, w, h, fmt, res_scale);
    targets.push_back(std::move(t));
    return targets.back().get();
}

GLuint fbo_for(Target *c, Target *d) {
    const u64 key = (u64)(u32)(uintptr_t)c << 32 | (u32)(uintptr_t)d;
    auto it = fbos.find(key);
    if (it != fbos.end()) return it->second;
    GLuint f;
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, f);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c->tex, 0);
    if (d) glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, d->tex, 0);
    const GLenum st = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    if (st != GL_FRAMEBUFFER_COMPLETE) LOG("[gl] framebuffer %08x/%08x incomplete: %x\n", c->addr, d ? d->addr : 0, st);
    fbos[key] = f;
    return f;
}

// ---------------------------------------------------------------- textures
struct Tex {
    GLuint id = 0;
    u64 hash = 0;
    u32 w = 0, h = 0, levels = 0;
    u64 last_use = 0;
    const TexRepl *repl = nullptr;  // the texture pack's picture it holds (runtime/gpu/texpack.h), or null: the game's own
};
std::unordered_map<const TexEntry *, Tex> textures;
u64 use_counter;
u64 tex_frame;      // frames presented, for the textures' last use (trim_textures)
u32 tex_trimmed;    // for the log
GLuint black_tex;
u64 tex_part_uploads, tex_part_rows;  // uploads of only the rows that changed, and their rows (texture_for), for the log
u64 repl_upload_bytes;  // texture packs' pictures uploaded this frame (texture_for; trim_textures starts the count again)

// A texture pack's picture is shown in the game's texture's place once its thread has decoded it (the game's own until then): of its own
// size, which only the sampling coordinates' 0..1 see. levels: how many the GL texture has, for its sampler.
GLuint texture_for(const TexEntry *e, u32 *levels_out = nullptr) {
    if (levels_out) *levels_out = e ? (u32)e->lv.size() : 0;
    if (!e || e->lv.empty() || !e->lv[0].w) return black_tex;
    Tex &t = textures[e];
    t.last_use = tex_frame;
    if (levels_out && t.id) *levels_out = t.levels;
    if (e->repl && t.id && t.repl == e->repl && t.hash == e->hash) return t.id;  // (the picture, uploaded: its pixels needn't be kept)
    const TexRepl *r = e->repl ? texpack_acquire(e->repl) : nullptr;
    if (r && repl_upload_bytes > (48u << 20)) r = nullptr;  // (a frame's uploads of pictures kept to 48 MB: the rest at the next frames)
    if (r) repl_upload_bytes += r->bytes;
    const u32 w = r ? r->lv[0].w : e->lv[0].w, h = r ? r->lv[0].h : e->lv[0].h;
    const u32 levels = r ? (u32)r->lv.size() : (u32)e->lv.size();
    if (levels_out) *levels_out = levels;
    if (t.id && t.hash == e->hash && t.repl == r && t.w == w && t.h == h && t.levels == levels) return t.id;
    const bool fresh = !t.id || t.w != w || t.h != h || t.levels != levels;
    if (fresh) {
        if (t.id) glDeleteTextures(1, &t.id);
        glGenTextures(1, &t.id);
        glBindTexture(GL_TEXTURE_2D, t.id);
        glTexStorage2D(GL_TEXTURE_2D, levels, GL_RGBA8, w, h);
        t.w = w, t.h = h, t.levels = levels;
    } else {
        glBindTexture(GL_TEXTURE_2D, t.id);
    }
    const u64 t0 = now_ns();
    if (r) {
        for (u32 l = 0; l < levels; l++)
            glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, r->lv[l].w, r->lv[l].h, GL_RGBA, GL_UNSIGNED_BYTE, r->lv[l].data.data());
    } else if (fresh || !e->dirty_from || e->dirty_from != t.hash || t.repl || levels != 1) {
        for (u32 l = 0; l < levels; l++)
            if (e->lv[l].w && !e->lv[l].data.empty())
                glTexSubImage2D(GL_TEXTURE_2D, l, 0, 0, e->lv[l].w, e->lv[l].h, GL_RGBA, GL_UNSIGNED_BYTE, e->lv[l].data.data());
    } else {
        // only the rows of tiles the game changed since the picture this texture holds (texcache_get decoded only those): a game that
        // animates a few tiles of a 1024x1024 sheet nearly every frame sent its 4 MB each time, a fifth of the GPU thread's time
        const TexImage &im = e->lv[0];
        for (size_t i = 0; i < e->dirty_rows.size();) {
            size_t j = i + 1;
            while (j < e->dirty_rows.size() && e->dirty_rows[j] == e->dirty_rows[j - 1] + 1) j++;
            const u32 rows = (u32)(j - i) * 8, y0 = im.h - 8 * (e->dirty_rows[j - 1] + 1);  // (lv's rows go up, the tiles' down)
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, y0, im.w, rows, GL_RGBA, GL_UNSIGNED_BYTE, im.data.data() + (size_t)y0 * im.w);
            tex_part_rows += rows;
            i = j;
        }
        tex_part_uploads++;
    }
    tex_upload_ns += now_ns() - t0;
    if (trace::on.load(std::memory_order_relaxed)) trace::add(trace::TEXTURE, 1, 0, trace::now() - (now_ns() - t0), trace::now());
    t.hash = e->hash;
    t.repl = r;
    return t.id;
}

// Textures no draw has used for about 10 s, deleted: once a second from gl_present. It ran only for the CPU-shaded batches (metal_flush), so
// with the vertex programs on the GPU none was ever deleted: game Z3 held 1000+ after 15 minutes and every draw cost twice what it did at
// first, until the game was closed (2026-11-22).
void trim_textures() {
    repl_upload_bytes = 0;
    if (++tex_frame % 60 || textures.size() < 256) return;
    for (auto it = textures.begin(); it != textures.end();)
        if (it->second.last_use + 600 < tex_frame) {
            glDeleteTextures(1, &it->second.id);
            it = textures.erase(it);
            tex_trimmed++;
        } else {
            ++it;
        }
}

// wrap as GX2 does: the border is the shader's
GLint wrap_mode(u32 w) {
    switch (w) {
    case 2: case 6: return GL_REPEAT;
    case 3: case 7: return GL_MIRRORED_REPEAT;
    default: return GL_CLAMP_TO_EDGE;
    }
}
std::unordered_map<u32, GLuint> samplers;
GLuint sampler_for(const TexUnitState &t, u32 levels) {
    const s32 bias = levels > 1 ? (s32)(t.bias * 16) : 0;
    const u32 key = t.wrap_s | t.wrap_t << 3 | t.mag_linear << 6 | t.min_linear << 7 | t.mip_linear << 8 | std::min<u32>(levels, 15) << 9 |
                    (u32)(bias & 0xffff) << 13;
    auto it = samplers.find(key);
    if (it != samplers.end()) return it->second;
    GLuint s;
    glGenSamplers(1, &s);
    glSamplerParameteri(s, GL_TEXTURE_WRAP_S, wrap_mode(t.wrap_s));
    glSamplerParameteri(s, GL_TEXTURE_WRAP_T, wrap_mode(t.wrap_t));
    glSamplerParameteri(s, GL_TEXTURE_MAG_FILTER, t.mag_linear ? GL_LINEAR : GL_NEAREST);
    GLint minf = t.min_linear ? GL_LINEAR : GL_NEAREST;
    if (levels > 1) minf = t.min_linear ? (t.mip_linear ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR_MIPMAP_NEAREST)
                                        : (t.mip_linear ? GL_NEAREST_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST);
    glSamplerParameteri(s, GL_TEXTURE_MIN_FILTER, minf);
    glSamplerParameterf(s, GL_TEXTURE_MIN_LOD, 0.0f);
    glSamplerParameterf(s, GL_TEXTURE_MAX_LOD, (float)(levels - 1));
    glSamplerParameterf(s, GL_TEXTURE_LOD_BIAS, levels > 1 ? t.bias : 0.0f);
    samplers[key] = s;
    return s;
}
GLuint lut_sampler;

// lighting, fog and procedural texture tables: 16-bit value and difference in RGBA8, the bytes in the order shadergen's lut_entry reads
inline u32 lut_texel(float val, float diff) {
    const u32 v = (u32)(std::clamp(val, 0.0f, 1.0f) * 65535.0f + 0.5f);
    const u32 d = (u32)((std::clamp(diff, -1.0f, 1.0f) + 1.0f) * 0.5f * 65535.0f + 0.5f);
    return (v >> 8) | (v & 255) << 8 | (d >> 8) << 16 | (d & 255) << 24;
}
template <class Luts>
struct LutCache {
    std::shared_ptr<const Luts> held;  // held, so no other table turns up at its address
    GLuint id = 0;
};
LutCache<LightLuts> light_cache;
LutCache<FogLut> fog_cache;
LutCache<ProcTexLuts> pt_cache;
std::vector<u32> lut_pixels;

GLuint lut_texture(GLuint &id, u32 w, u32 h) {
    if (!id) {
        glGenTextures(1, &id);
        glBindTexture(GL_TEXTURE_2D, id);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    } else {
        glBindTexture(GL_TEXTURE_2D, id);
    }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, lut_pixels.data());
    return id;
}
// 64 lighting tables kept as textures (raster.cpp gives back the same snapshot for the same values). game K's levels write a few hundred
// different ones a second, a handful a frame: a slot is written again only after 63 others, by when the draws that read it are done (writing
// a texture the GPU may still read cost 0.64 ms a table), and only the rows that differ from what the slot held (2026-12-03).
LutCache<LightLuts> light_caches[64];
u32 light_cache_next;
u64 light_lut_uploads, light_lut_rows, light_lut_ns, light_lut_up_ns;  // for the log
GLuint light_lut(const std::shared_ptr<const LightLuts> &l) {
    if (!l) return black_tex;
    if (light_cache.held == l) return light_cache.id;
    for (auto &c : light_caches)
        if (c.held == l) {
            light_cache = c;  // (the last one used, checked first)
            return c.id;
        }
    const u64 t0 = now_ns();
    LutCache<LightLuts> &c = light_caches[light_cache_next++ % 64];
    const std::shared_ptr<const LightLuts> old = c.held;
    c.held = l;
    if (!c.id) {
        glGenTextures(1, &c.id);
        glBindTexture(GL_TEXTURE_2D, c.id);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256, 24);
    } else {
        glBindTexture(GL_TEXTURE_2D, c.id);
    }
    lut_pixels.resize(256);
    u64 up = 0;
    for (u32 y = 0; y < 24; y++) {
        if (old && !memcmp(old->val[y], l->val[y], sizeof l->val[y]) && !memcmp(old->diff[y], l->diff[y], sizeof l->diff[y])) continue;
        for (u32 x = 0; x < 256; x++) lut_pixels[x] = lut_texel(l->val[y][x], l->diff[y][x]);
        const u64 u0 = now_ns();
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, (GLint)y, 256, 1, GL_RGBA, GL_UNSIGNED_BYTE, lut_pixels.data());
        up += now_ns() - u0;
        light_lut_rows++;
    }
    light_cache = c;
    light_lut_uploads++;
    light_lut_ns += now_ns() - t0;
    light_lut_up_ns += up;
    return c.id;
}
GLuint fog_lut(const std::shared_ptr<const FogLut> &f) {
    if (!f) return black_tex;
    if (fog_cache.held == f) return fog_cache.id;
    fog_cache.held = f;
    lut_pixels.resize(128);
    for (u32 x = 0; x < 128; x++) lut_pixels[x] = lut_texel(f->val[x], f->diff[x]);
    return lut_texture(fog_cache.id, 128, 1);
}
GLuint proctex_lut(const std::shared_ptr<const ProcTexLuts> &p) {
    if (!p) return black_tex;
    if (pt_cache.held == p) return pt_cache.id;
    pt_cache.held = p;
    lut_pixels.assign(256 * 5, 0);
    for (u32 x = 0; x < 128; x++) {
        lut_pixels[x] = lut_texel(p->noise_v[x], p->noise_d[x]);
        lut_pixels[256 + x] = lut_texel(p->cmap_v[x], p->cmap_d[x]);
        lut_pixels[512 + x] = lut_texel(p->amap_v[x], p->amap_d[x]);
    }
    for (u32 x = 0; x < 256; x++) {
        lut_pixels[768 + x] = p->color[x];  // r | g << 8 | b << 16 | a << 24: GL's byte order already
        u32 diff = 0;
        for (u32 k = 0; k < 4; k++) diff |= (u32)(p->cdiff[x][k] / 2 + 128) << (8 * k);
        lut_pixels[1024 + x] = diff;
    }
    return lut_texture(pt_cache.id, 256, 5);
}
GLuint proctex_rand_tex() {
    static GLuint id;
    if (id) return id;
    lut_pixels.resize(144 * 144);
    for (u32 y = 0; y < 144; y++)
        for (u32 x = 0; x < 144; x++) lut_pixels[y * 144 + x] = (u32)((proctex_rand(x, y) + 1.0f) * 127.5f + 0.5f);  // in r
    return lut_texture(id, 144, 144);
}

// ---------------------------------------------------------------- uniforms (shadergen's blocks, std140)
struct PsUni {
    float depth[4];
    s32 scissor[4];
    float konst[6][4];
    float tevinit[3][4];
    float fog[4];
    float border[3][4];
    float shadow[4];
    float lscale0[4], lscale1[4], ambient[4];
    struct { float spec0[4], spec1[4], diffuse[4], ambient[4], pos[4], spot[4], att[4]; } lights[8];
};
struct PsProctex {
    float v[5][4];
};
// what gen_uber_fs() reads after PsUni, in place of a compiled-in state (gx2_backend's PsUber)
struct PsUber {
    s32 csrc[6][4], cmod[6][4], asrc[6][4], amod[6][4], stage[6][4];
    float tex_coord[3][4], tex_add[3][4];
    s32 wrap[3][4];
    s32 uber[4];
    s32 lit[4], lit2[4], lit3[4], lit4[4], sel[7][4], light[4][4], light2[4][4];  // only the lit one reads these
};
constexpr u32 PS_EXTRA = sizeof(PsUber) > sizeof(PsProctex) ? sizeof(PsUber) : sizeof(PsProctex);
struct VsUni {
    float f[96][4];
    float draw[4];
};

inline void put_rgba(float *d, u32 c) {
    for (u32 k = 0; k < 4; k++) d[k] = ((c >> (8 * k)) & 255) / 255.0f;
}
inline void put3(float *d, const float *v, float w = 0) { d[0] = v[0], d[1] = v[1], d[2] = v[2], d[3] = w; }

// a draw's fragment block, as gx2_backend's set_fragment fills it (without the byte swaps)
u32 fragment_uniforms(const DrawState &ds, u8 *out, bool uber) {
    const u32 lights = ds.lighting ? std::min<u32>(ds.light.num_lights, 8) : 0;
    const bool proctex = !uber && ds.need_shade && uses_proctex(ds);
    auto *u = (PsUni *)out;
    memset(u, 0, sizeof(PsUni) + PS_EXTRA);
    u->depth[0] = ds.depth_scale;
    u->depth[1] = ds.depth_offset;
    u->depth[2] = (float)ds.alpha_ref;
    u->depth[3] = draw_q * 0.25f;  // the scale it is drawn at (the scissor's test in window pixels divides by it)
    u->scissor[0] = ds.sc_x1, u->scissor[1] = ds.sc_y1, u->scissor[2] = ds.sc_x2, u->scissor[3] = ds.sc_y2;
    for (u32 k = 0; k < 6; k++) put_rgba(u->konst[k], ds.tev[k].konst);
    put_rgba(u->tevinit[0], ds.tev_init_out);
    put_rgba(u->tevinit[1], ds.tev_init_buf);
    put_rgba(u->tevinit[2], ds.tev_init_next);
    put_rgba(u->fog, ds.fog_color | 0xff000000u);
    for (u32 k = 0; k < 3; k++) put_rgba(u->border[k], ds.tex[k].border);
    u->shadow[0] = ds.tex[0].shadow_bias / 16777215.0f * 2;
    if (lights) {
        const LightingState &l = ds.light;
        const LutSel *sels[7] = {&l.d0, &l.d1, &l.sp, &l.fr, &l.rb, &l.rg, &l.rr};
        for (u32 k = 0; k < 4; k++) u->lscale0[k] = sels[k]->scale;
        for (u32 k = 0; k < 3; k++) u->lscale1[k] = sels[k + 4]->scale;
        put3(u->ambient, l.global_ambient);
        for (u32 k = 0; k < lights; k++) {
            const LightState &s = l.lights[k];
            auto &d = u->lights[k];
            put3(d.spec0, s.spec0);
            put3(d.spec1, s.spec1);
            put3(d.diffuse, s.diffuse);
            put3(d.ambient, s.ambient);
            // a light with a direction and no distance: its vector of length 1, which shader_text::lean_fs counts on
            const float len2 = s.pos[0] * s.pos[0] + s.pos[1] * s.pos[1] + s.pos[2] * s.pos[2];
            if (s.directional && !s.dist_atten && len2 > 0) {
                const float by = 1.0f / sqrtf(len2), unit[3] = {s.pos[0] * by, s.pos[1] * by, s.pos[2] * by};
                put3(d.pos, unit);
            } else {
                put3(d.pos, s.pos);
            }
            put3(d.spot, s.spot);
            d.att[0] = s.da_scale;
            d.att[1] = s.da_bias;
        }
    }
    if (uber) {
        uber_draws++;
        auto *b = (PsUber *)(u + 1);
        auto put_i = [](s32 *d, u32 x, u32 y, u32 z, u32 w) { d[0] = (s32)x, d[1] = (s32)y, d[2] = (s32)z, d[3] = (s32)w; };
        for (u32 i = 0; i < ds.tev_count; i++) {
            const TevStageState &t = ds.tev[ds.tev_list[i]];
            put_i(b->csrc[i], t.csrc[0], t.csrc[1], t.csrc[2], t.cop);
            put_i(b->cmod[i], t.cmod[0], t.cmod[1], t.cmod[2], t.cmul);
            put_i(b->asrc[i], t.asrc[0], t.asrc[1], t.asrc[2], t.aop);
            put_i(b->amod[i], t.amod[0], t.amod[1], t.amod[2], t.amul);
            put_i(b->stage[i], ds.tev_list[i], t.upd_rgb, t.upd_a, 0);
        }
        for (u32 k = 0; k < 3; k++) {
            const TexUnitState &t = ds.tex[k];
            const bool on = ds.need_tex[k] && !t.null_tex;
            const float use[4] = {t.coord == 0 ? 1.0f : 0.0f, t.coord == 1 ? 1.0f : 0.0f, t.coord >= 2 ? 1.0f : 0.0f, on ? 1.0f : 0.0f};
            memcpy(b->tex_coord[k], use, sizeof use);
            put_rgba(b->tex_add[k], ds.need_tex[k] && t.null_tex ? 0xff000000u : 0);
            put_i(b->wrap[k], on ? t.wrap_s : 0, on ? t.wrap_t : 0, 0, 0);
        }
        put_i(b->uber, ds.tev_count, ds.alpha_test ? ds.alpha_func : ~0u, ds.fog ? (ds.fog_flip ? 2 : 1) : 0,
              ds.need_tex[0] && !ds.tex[0].null_tex && ds.tex[0].type == 3);
        if (ds.lighting) {
            const LightingState &l = ds.light;
            const u32 n = std::min<u32>(l.num_lights, 4);
            put_i(b->lit, n, l.bump_mode, l.bump_sel & 3, l.bump_renorm);
            put_i(b->lit2, l.config == 8, l.shadow_enable ? l.shadow_sel & 3 : ~0u, l.shadow_invert, l.shadow_alpha);
            put_i(b->lit3, l.primary_alpha, l.secondary_alpha, l.clamp_highlights, 0);
            put_i(b->lit4, l.shadow_primary, l.shadow_secondary, 0, 0);
            const LutSel *sels[7] = {&l.d0, &l.d1, &l.sp, &l.fr, &l.rb, &l.rg, &l.rr};
            for (u32 k = 0; k < 7; k++) put_i(b->sel[k], sels[k]->enabled, sels[k]->abs, sels[k]->input, 0);
            for (u32 k = 0; k < n; k++) {
                const LightState &s = l.lights[k];
                put_i(b->light[k], s.num, s.directional, s.two_sided, s.shadow);
                put_i(b->light2[k], s.geo0, s.geo1, s.dist_atten, s.spot_atten);
            }
        }
        return sizeof(PsUni) + sizeof(PsUber);
    }
    if (proctex) {
        const ProcTexState &p = ds.proctex;
        const bool on = ds.need_tex[3], noise = on && p.noise;
        auto *pt = (PsProctex *)(u + 1);
        const float v[5][4] = {
            {noise ? p.noise_amp_u : 0, noise ? p.noise_amp_v : 0, p.noise_phase_u, p.noise_phase_v},
            {9 * p.noise_freq_u, 9 * p.noise_freq_v, (float)p.lut_offset, (float)p.lut_width - 1},
            {p.coord == 0 ? 1.0f : 0.0f, p.coord == 1 ? 1.0f : 0.0f, p.coord >= 2 ? 1.0f : 0.0f, on ? 1.0f : 0.0f},
            {(float)p.u_clamp, (float)p.v_clamp, (float)p.u_shift, (float)p.v_shift},
            {(float)p.color_comb, (float)p.alpha_comb, p.separate_alpha ? 1.0f : 0.0f, p.filter == 1 || p.filter == 3 || p.filter == 5 ? 1.0f : 0.0f},
        };
        memcpy(pt->v, v, sizeof v);
        return sizeof(PsUni) + sizeof(PsProctex);
    }
    return sizeof(PsUni);
}

// ---------------------------------------------------------------- render state
// what set_state sent last: a draw with the same sends nothing (a run of sprites or tiles repeats it draw after draw). Whatever else sets
// GL state (blits, clears, presenting) drops it (state_valid = pipe_valid = false).
struct StateKey {
    float vp[4];
    s32 sc[4];
    u32 scissor_mode, cull, color_mask, blend_color, st[3], scale;
    u8 color_write, blend, logic_op, f[6], depth_test, depth_write, depth_func, stencil, st_ops[4], has_depth;
};
StateKey state_sent;

void set_state(const DrawState &ds, bool has_depth) {
    StateKey k;
    memset(&k, 0, sizeof k);  // the padding too: compared as bytes
    k.vp[0] = ds.vp_x, k.vp[1] = ds.vp_y, k.vp[2] = ds.vp_hw, k.vp[3] = ds.vp_hh;
    k.scissor_mode = ds.scissor_mode;
    if (ds.scissor_mode == 3) k.sc[0] = ds.sc_x1, k.sc[1] = ds.sc_y1, k.sc[2] = ds.sc_x2, k.sc[3] = ds.sc_y2;
    k.cull = ds.cull, k.color_mask = ds.color_write ? ds.color_mask : 0, k.color_write = ds.color_write, k.blend = ds.blend;
    k.logic_op = (u8)ds.logic_op, k.scale = draw_q, k.has_depth = has_depth;
    if (ds.blend) {
        k.f[0] = (u8)ds.sf_rgb, k.f[1] = (u8)ds.df_rgb, k.f[2] = (u8)ds.eq_rgb, k.f[3] = (u8)ds.sf_a, k.f[4] = (u8)ds.df_a, k.f[5] = (u8)ds.eq_a;
        k.blend_color = ds.blend_color;
    }
    k.depth_test = ds.depth_test, k.depth_write = ds.depth_write, k.depth_func = (u8)ds.depth_func, k.stencil = ds.stencil;
    if (ds.stencil) {
        k.st_ops[0] = (u8)ds.st_func, k.st_ops[1] = (u8)ds.st_zpass, k.st_ops[2] = (u8)ds.st_zfail, k.st_ops[3] = (u8)ds.st_fail;
        k.st[0] = ds.st_mask_in, k.st[1] = ds.st_mask_w, k.st[2] = ds.st_ref;
    }
    if (state_valid && !memcmp(&k, &state_sent, sizeof k)) return;
    state_sent = k;
    state_valid = true;
    const float S = draw_q * 0.25f;
    {  // each viewport a target is drawn with, once: for the log (which part of a shared target a screen's draws go to)
        static std::vector<u64> seen;
        const u64 key = (u64)ds.rt.color_addr << 32 ^ (u64)(u32)(s32)ds.vp_x << 48 ^ (u64)(u32)(s32)ds.vp_y << 36 ^ (u64)(u32)(ds.vp_hw * 2) << 12 ^ (u32)(ds.vp_hh * 2) ^
                        (u64)ds.scissor_mode << 60;
        if (seen.size() < 24 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
            seen.push_back(key);
            LOG("[gl] viewport %g %g %gx%g in target %08x %ux%u; scissor mode %u (%d %d to %d %d); depth test %d func %u write %d, stencil %d\n",
                (double)ds.vp_x, (double)ds.vp_y, (double)(2 * ds.vp_hw), (double)(2 * ds.vp_hh), ds.rt.color_addr, ds.rt.w, ds.rt.h, (unsigned)ds.scissor_mode,
                (int)ds.sc_x1, (int)ds.sc_y1, (int)ds.sc_x2, (int)ds.sc_y2, (int)ds.depth_test, (unsigned)ds.depth_func, (int)ds.depth_write, (int)ds.stencil);
        }
    }
    glViewport((GLint)(ds.vp_x * S), (GLint)(ds.vp_y * S), (GLsizei)(2 * ds.vp_hw * S), (GLsizei)(2 * ds.vp_hh * S));
    if (ds.scissor_mode == 3) {
        glEnable(GL_SCISSOR_TEST);
        const s32 w = ds.rt.w, h = ds.rt.h;
        const s32 x1 = std::clamp<s32>(ds.sc_x1, 0, w), x2 = std::clamp<s32>(ds.sc_x2, 0, w);
        const s32 y1 = std::clamp<s32>(ds.sc_y1, 0, h), y2 = std::clamp<s32>(ds.sc_y2, 0, h);
        const auto at = [](s32 v) { return (v * (s32)draw_q + 2) >> 2; };  // (rounded: a pixel is in where its centre is)
        glScissor(at(x1), at(y1), std::max(0, at(x2) - at(x1)), std::max(0, at(y2) - at(y1)));
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    // PICA culling by winding in window coordinates, y up: 1 keeps clockwise triangles, 2 counter-clockwise ones
    if (ds.cull == 1 || ds.cull == 2) {
        glEnable(GL_CULL_FACE);
        glCullFace(GL_BACK);
        glFrontFace(ds.cull == 1 ? GL_CW : GL_CCW);
    } else {
        glDisable(GL_CULL_FACE);
    }
    const u32 m = ds.color_write ? ds.color_mask : 0;
    glColorMask((m & 0xff) != 0, (m & 0xff00) != 0, (m & 0xff0000) != 0, (m & 0xff000000u) != 0);
    static const GLenum k_rop[16] = {GL_CLEAR, GL_AND, GL_AND_REVERSE, GL_COPY, GL_SET, GL_COPY_INVERTED, GL_NOOP, GL_INVERT,
                                     GL_NAND, GL_OR, GL_NOR, GL_XOR, GL_EQUIV, GL_AND_INVERTED, GL_OR_REVERSE, GL_OR_INVERTED};
    // (blending that takes the new colour whole is no blending: the GPU needn't read the old one, nor draw what an opaque draw covers)
    const bool replaces = ds.sf_rgb == 1 && ds.sf_a == 1 && !ds.df_rgb && !ds.df_a && !ds.eq_rgb && !ds.eq_a;
    if (ds.blend && replaces) {
        glDisable(GL_BLEND);
        glDisable(GL_COLOR_LOGIC_OP);
    } else if (ds.blend) {
        glDisable(GL_COLOR_LOGIC_OP);
        glEnable(GL_BLEND);
        static const GLenum k_factor[15] = {GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA,
                                            GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_CONSTANT_COLOR, GL_ONE_MINUS_CONSTANT_COLOR,
                                            GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA, GL_SRC_ALPHA_SATURATE};
        static const GLenum k_eq[5] = {GL_FUNC_ADD, GL_FUNC_SUBTRACT, GL_FUNC_REVERSE_SUBTRACT, GL_MIN, GL_MAX};
        glBlendFuncSeparate(k_factor[std::min<u32>(ds.sf_rgb, 14)], k_factor[std::min<u32>(ds.df_rgb, 14)], k_factor[std::min<u32>(ds.sf_a, 14)],
                            k_factor[std::min<u32>(ds.df_a, 14)]);
        glBlendEquationSeparate(k_eq[std::min<u32>(ds.eq_rgb, 4)], k_eq[std::min<u32>(ds.eq_a, 4)]);
        const u32 bc = ds.blend_color;
        glBlendColor((bc & 255) / 255.0f, ((bc >> 8) & 255) / 255.0f, ((bc >> 16) & 255) / 255.0f, (bc >> 24) / 255.0f);
    } else {
        glDisable(GL_BLEND);
        const GLenum op = k_rop[ds.logic_op & 15];
        if (op == GL_COPY) {
            glDisable(GL_COLOR_LOGIC_OP);
        } else {
            glEnable(GL_COLOR_LOGIC_OP);
            glLogicOp(op);
        }
    }
    static const GLenum k_cmp[8] = {GL_NEVER, GL_ALWAYS, GL_EQUAL, GL_NOTEQUAL, GL_LESS, GL_LEQUAL, GL_GREATER, GL_GEQUAL};
    // the PICA writes depth with its test off; GL doesn't without the test, so it stays on and always passes
    if (has_depth && (ds.depth_test || ds.depth_write)) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(ds.depth_test ? k_cmp[ds.depth_func & 7] : GL_ALWAYS);
        glDepthMask(ds.depth_write ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    if (has_depth && ds.stencil) {
        static const GLenum k_sop[8] = {GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR, GL_INVERT, GL_INCR_WRAP, GL_DECR_WRAP};
        glEnable(GL_STENCIL_TEST);
        glStencilFunc(k_cmp[ds.st_func & 7], ds.st_ref, ds.st_mask_in);
        glStencilMask(ds.st_mask_w);
        glStencilOp(k_sop[ds.st_fail & 7], k_sop[ds.st_zfail & 7], k_sop[ds.st_zpass & 7]);
    } else {
        glDisable(GL_STENCIL_TEST);
    }
}

// a colour target holding what a texture unit reads (render to texture): the address, size and format the same. Texture formats 2 and 3
// (RGBA5551, RGB565) are the colour buffer's 3 and 2 (cbuf_to_pixfmt's numbering); depth and the 8-bit and smaller formats aren't targets.
// A texture is a power of two high and a target needn't be: game Z3 draws (and transfers) its effects into 256x200 and samples them as 256x256,
// its top 200 rows (log, 2026-11-21: each through memory, 240 write-backs in 10 s, 20 fps in the opening scene). Such a target is sampled
// as a texture of the texture's height made from it (padded_texture), *padded set.
// The target may also start some rows of tiles into the texture (*above: the texture's rows before it): one game draws its battles into
// the last 416 rows of a 256x512 texture, 96 rows in, and reads the texture every frame: a write-back of the frame (the GPU drained), a
// decode and an upload each time, 270 to 290 in 10 s, the battles at 30 fps with the GPU thread over 90% busy (console log, 2026-12-05).
// A depth buffer read as an RGBA8 texture of its own size (game P game P's outlines read its D24S8 one so, 2026-11-21: each one a
// write-back, a decode and an upload, 25 a second) is sampled from a colour copy the GPU makes of it (depth_colour_update), *as_colour set.
Target *target_at(u32 addr, u32 w, u32 h, u32 tex_fmt, bool *padded = nullptr, bool *as_colour = nullptr, u32 *above = nullptr) {
    static const s8 k_pix[5] = {0, 1, 3, 2, 4};
    if (above) *above = 0;
    if (padded) *padded = false;
    if (as_colour) *as_colour = false;
    if (tex_fmt > 4) return nullptr;
    for (auto &t : targets)
        if (!t->depth && t->addr == addr && t->w == w && t->h == h && t->synced && (s32)cbuf_to_pixfmt(t->fmt) == k_pix[tex_fmt]) return t.get();
    if (as_colour && effects_on && tex_fmt == 0)
        for (auto &t : targets)
            if (t->depth && t->fmt == 3 && t->addr == addr && t->w == w && t->h == h && t->synced) {
                *as_colour = true;
                return t.get();
            }
    if (!padded || !effects_on || (h & (h - 1)) || h > 1024) return nullptr;
    for (auto &t : targets)
        if (!t->depth && t->addr == addr && t->w == w && t->h < h && t->h * 2 > h && t->synced && (s32)cbuf_to_pixfmt(t->fmt) == k_pix[tex_fmt]) {
            *padded = true;
            return t.get();
        }
    if (above)
        for (auto &t : targets) {
            if (t->depth || t->addr <= addr || t->w != w || !t->synced || (s32)cbuf_to_pixfmt(t->fmt) != k_pix[tex_fmt] || t->h * 2 <= h) continue;
            const u32 tile_row = w * 8 * color_bpp(t->fmt), off = t->addr - addr;
            if (off % tile_row || off / tile_row * 8 + t->h > h) continue;
            *above = off / tile_row * 8;
            *padded = true;
            return t.get();
        }
    return nullptr;
}

void depth_colour_update(Target &t);  // below, by the presenting shaders

// before a draw's framebuffer is bound: the depth targets its texture units read as colour, made up to date (a pass of their own)
void prepare_depth_samples(const DrawState &ds) {
    if (!ds.need_shade) return;
    if (dyn_on)  // (and those drawn at another scale, whole)
        for (u32 k = 0; k < 3; k++) {
            const TexUnitState &t = ds.tex[k];
            if (!ds.need_tex[k] || t.null_tex) continue;
            bool padded, as_colour;
            u32 above;
            for (u32 f = 0, n = k == 0 && (t.type == 1 || t.type == 4) ? 6 : 1; f < n; f++)
                if (!t.face[f])
                    if (Target *rt = target_at(t.face_addr[f], t.w, t.h, t.fmt, &padded, &as_colour, &above)) whole(*rt);
        }
    for (u32 k = 0; k < 3; k++) {
        const TexUnitState &t = ds.tex[k];
        if (!ds.need_tex[k] || t.null_tex || t.face[0]) continue;
        bool padded, as_colour;
        if (Target *rt = target_at(t.face_addr[0], t.w, t.h, t.fmt, &padded, &as_colour); rt && as_colour) depth_colour_update(*rt);
    }
}

// The target's pixels as the texture's top rows (GL's highest: memory row y is GL row h - 1 - y in both), copied again when the target
// changes. glCopyImageSubData leaves the framebuffer, scissor and masks alone (this runs between a draw's state and the draw). The rows
// under it are the texture's memory past the target, which the game doesn't sample: left clear.
u64 padded_copies, piece_targets;  // for the log (piece_targets: gl_target_as_texture's textures inside targets, kept on the GPU)
GLuint padded_texture(Target &t, u32 th, u32 above) {
    const u32 S = res_scale;
    if (t.pad_tex && t.pad_h == th && t.pad_above == above && t.pad_scale == S && t.pad_version == t.version) return t.pad_tex;
    if (!t.pad_tex || t.pad_h != th || t.pad_scale != S) {
        if (t.pad_tex) glDeleteTextures(1, &t.pad_tex);
        GLint unit;  // bind_textures has a draw's unit active and binds what this returns to it: that unit stays the active one
        glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        static std::vector<u32> zeros;
        zeros.assign((size_t)t.w * S * th * S, 0);
        glGenTextures(1, &t.pad_tex);
        glActiveTexture(GL_TEXTURE11);  // (a unit no draw uses: the draw's own bindings stay)
        glBindTexture(GL_TEXTURE_2D, t.pad_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w * S, th * S, 0, GL_RGBA, GL_UNSIGNED_BYTE, zeros.data());
        sample_alpha_as_one(t.fmt);
        glActiveTexture((GLenum)unit);
        t.pad_h = th, t.pad_scale = S;
    }
    t.pad_above = above;  // (the texture's rows before the target are its highest in GL: the target's start that many rows lower)
    glCopyImageSubData(t.tex, GL_TEXTURE_2D, 0, 0, 0, 0, t.pad_tex, GL_TEXTURE_2D, 0, 0, (GLint)((th - above - t.h) * S), 0, (GLsizei)(t.w * S),
                       (GLsizei)(t.h * S), 1);
    t.pad_version = t.version;
    padded_copies++;
    return t.pad_tex;
}
u64 rtt_samples;  // for the log

// For the 60 fps option: the render target each unit of a draw samples (bind_textures sets it), as the texture it was sampled as
struct SampledTarget {
    Target *t = nullptr;  // null: a texture of the game's
    GLuint tex = 0;
    bool padded = false;
    u32 h = 0, above = 0;  // the texture's height in the 3DS's pixels; padded: the rows over the target
} sampled_now, sampled_units[3];
bool f60_unit_texture(u32 unit, GLuint *id);  // below: a kept draw's, when it is drawn again

// a unit's texture: decoded from guest memory, or a render target sampled as it is (face null, raster.cpp's gl_target_as_texture)
GLuint unit_texture(const TexUnitState &t, u32 f, u32 *levels) {
    if (const TexEntry *e = t.face[f]) return texture_for(e, levels);
    *levels = 1;
    bool padded, as_colour;
    u32 above;
    if (Target *rt = target_at(t.face_addr[f], t.w, t.h, t.fmt, &padded, &as_colour, &above)) {
        rtt_samples++;
        sampled_now = {rt, 0, padded, padded ? (u32)t.h : rt->h, above};
        if (as_colour) return rt->dcol_tex ? rt->dcol_tex : black_tex;  // (prepare_depth_samples made it)
        if (padded) {  // which, the first few (the sky after the a cave in game Z3: stripes, 2026-11-21)
            static std::vector<u64> seen;
            const u64 key = (u64)t.face_addr[f] << 32 | t.w << 20 | t.h << 8 | t.fmt;
            if (seen.size() < 8 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
                seen.push_back(key);
                LOG("[gl] texture %08x %ux%u format %u (wrap %u %u, coord %u, type %u) sampled from target %ux%u, taller\n", t.face_addr[f], t.w, t.h,
                    t.fmt, t.wrap_s, t.wrap_t, t.coord, t.type, rt->w, rt->h);
            }
            return padded_texture(*rt, t.h, above);
        }
        return rt->tex;
    }
    return black_tex;
}

// One frame's draws in the log, asked for from the menu (gl_log_frame): what each draws with, the ones skipped too. For a picture that
// is wrong with nothing in the log to say which draw it is (a game's sky plain grey, 2026-12-05).
int frame_log;  // 1: asked for, 2: being logged
u32 frame_log_n, frame_log_shown, frame_log_after;  // draws logged, images shown since asked, and since the first draw
void log_draw(const DrawState &ds, const char *path, u32 count, u64 vkey, const char *skipped) {
    if (frame_log != 2 || frame_log_n >= 1500) return;
    frame_log_n++;
    char b[1400];
    int n = snprintf(b, sizeof b, "[frame] %u %s%s%s: %u vertices, target %08x %ux%u viewport %.0fx%.0f at %.0f,%.0f, scissor %u (%d,%d-%d,%d); depth test %d func %u "
                     "write %d scale %g offset %g%s; blend %d eq %u/%u factors %u,%u/%u,%u const %08x logic %u; alpha test %d func %u ref %u; stencil %d; "
                     "cull %u; mask %08x; fog %d %08x; lit %d (%u lights); buffer %08x; fs %016llx vs %016llx;",
                     frame_log_n, path, skipped ? " NOT DRAWN: " : "", skipped ? skipped : "", count, ds.rt.color_addr, ds.rt.w, ds.rt.h, ds.vp_hw * 2, ds.vp_hh * 2,
                     ds.vp_x, ds.vp_y, ds.scissor_mode, ds.sc_x1, ds.sc_y1, ds.sc_x2, ds.sc_y2, ds.depth_test, ds.depth_func, ds.depth_write, ds.depth_scale,
                     ds.depth_offset, ds.wbuffer ? " w-buffer" : "", ds.blend, ds.eq_rgb, ds.eq_a, ds.sf_rgb, ds.df_rgb, ds.sf_a, ds.df_a, ds.blend_color,
                     ds.logic_op, ds.alpha_test, ds.alpha_func, ds.alpha_ref, ds.stencil, ds.cull, ds.color_mask, ds.fog, ds.fog_color, ds.lighting,
                     ds.lighting ? ds.light.num_lights : 0, ds.tev_buf_color, (unsigned long long)fs_draw_key(ds), (unsigned long long)vkey);
    for (u32 k = 0; k < 3 && n < (int)sizeof b - 200; k++) {
        if (!ds.need_tex[k]) continue;
        const TexUnitState &t = ds.tex[k];
        n += snprintf(b + n, sizeof b - n, " tex%u %08x %ux%u format %u%s wrap %u,%u;", k, t.face_addr[0], t.w, t.h, t.fmt,
                      t.null_tex ? " (none)" : t.face[0] ? "" : " (a render target)", t.wrap_s, t.wrap_t);
        // what memory holds there (first level): a texture of zeros draws nothing (text that never showed, 2026-12-08)
        const u32 tb = texture_level_bytes(t.w, t.h, t.fmt);
        const u8 *tp = pptr(t.face_addr[0]);
        if (tb && tp && pptr(t.face_addr[0] + tb - 1) && n < (int)sizeof b - 200) {
            u32 nz = 0;
            for (u32 i = 0; i < tb; i++) nz += tp[i] != 0;
            n += snprintf(b + n, sizeof b - n, " (memory: %u of %u bytes not 0, hash %016llx);", nz, tb, (unsigned long long)hash_bytes(tp, tb));
        }
        // and what the texture cache decoded for it (what the GPU gets): memory read at another time shows here as another hash
        if (const TexEntry *e = t.face[0]; e && !e->lv.empty() && n < (int)sizeof b - 200) {
            const TexImage &im = e->lv[0];
            u32 seen = 0;
            for (u32 px : im.data) seen += (px >> 24) != 0;
            n += snprintf(b + n, sizeof b - n, " (decoded: %u of %zu pixels not clear, from hash %016llx%s);", seen, im.data.size(),
                          (unsigned long long)e->hash, e->stale ? ", stale" : "");
        }
    }
    if (ds.need_tex[3] && n < (int)sizeof b - 200) n += snprintf(b + n, sizeof b - n, " procedural texture;");
    for (u32 i = 0; i < ds.tev_count && i < 6 && n < (int)sizeof b - 200; i++) {
        const TevStageState &s = ds.tev[ds.tev_list[i]];
        n += snprintf(b + n, sizeof b - n, " stage %u: colour %u.%u,%u.%u,%u.%u op %u x%u, alpha %u.%u,%u.%u,%u.%u op %u x%u, k %08x;", ds.tev_list[i], s.csrc[0],
                      s.cmod[0], s.csrc[1], s.cmod[1], s.csrc[2], s.cmod[2], s.cop, s.cmul, s.asrc[0], s.amod[0], s.asrc[1], s.amod[1], s.asrc[2], s.amod[2],
                      s.aop, s.amul, s.konst);
    }
    LOG("%s\n", b);
}

u64 bind_units_ns, bind_luts_ns;  // for the log: bind_textures' time on the three units, and on the tables after them
void bind_textures(const DrawState &ds) {
    if (!ds.need_shade) {
        for (auto &u : sampled_units) u = {};
        return;
    }
    const u64 b0 = now_ns();
    struct Lap {
        u64 t0;
        ~Lap() { bind_luts_ns += now_ns() - t0; }
    };
    for (u32 k = 0; k < 3; k++) {
        const TexUnitState &t = ds.tex[k];
        sampled_units[k] = {};
        glActiveTexture(GL_TEXTURE0 + k);
        if (!ds.need_tex[k] || t.null_tex) {
            glBindTexture(GL_TEXTURE_2D, black_tex);
            glBindSampler(k, lut_sampler);
            continue;
        }
        u32 lv = 1;
        GLuint id;
        sampled_now = {};
        if (!f60_unit_texture(k, &id)) id = unit_texture(t, 0, &lv);
        sampled_units[k] = sampled_now, sampled_units[k].tex = id;
        glBindTexture(GL_TEXTURE_2D, id);
        glBindSampler(k, sampler_for(t, lv));
        if (k == 0 && (t.type == 1 || t.type == 4))
            for (u32 f = 1; f < 6; f++) {
                u32 flv;
                const GLuint fid = unit_texture(t, f, &flv);
                glActiveTexture(GL_TEXTURE0 + 2 + f);
                glBindTexture(GL_TEXTURE_2D, fid != black_tex ? fid : id);
                glBindSampler(2 + f, sampler_for(t, fid != black_tex ? flv : lv));
            }
    }
    const u64 b1 = now_ns();
    bind_units_ns += b1 - b0;
    Lap lap{b1};
    if (ds.lighting) {
        glActiveTexture(GL_TEXTURE8);
        glBindTexture(GL_TEXTURE_2D, light_lut(ds.light.luts));
        glBindSampler(8, lut_sampler);
    }
    if (ds.fog) {
        glActiveTexture(GL_TEXTURE9);
        glBindTexture(GL_TEXTURE_2D, fog_lut(ds.fog_lut));
        glBindSampler(9, lut_sampler);
    }
    if (uses_proctex(ds)) {
        glActiveTexture(GL_TEXTURE10);
        glBindTexture(GL_TEXTURE_2D, ds.need_tex[3] ? proctex_lut(ds.proctex.luts) : black_tex);
        glBindSampler(10, lut_sampler);
        glActiveTexture(GL_TEXTURE11);
        glBindTexture(GL_TEXTURE_2D, proctex_rand_tex());
        glBindSampler(11, lut_sampler);
    }
}

void make_fixed_objects() {
    if (black_tex) return;
    glGenTextures(1, &black_tex);
    glBindTexture(GL_TEXTURE_2D, black_tex);
    const u32 black = 0xff000000u;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &black);
    glGenSamplers(1, &lut_sampler);
    glSamplerParameteri(lut_sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glSamplerParameteri(lut_sampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glSamplerParameteri(lut_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(lut_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

// for the log: what the GPU did since the last report
u64 st_draws, st_tris, st_batches;
u64 last_report_frame;
std::vector<u8> ubo_data;
std::vector<u32> indices;
}  // namespace

// ---------------------------------------------------------------- the backend interface
bool metal_init() {
    if (!switch_gl_enabled()) {
        LOG("[gl] renderer: software (renderer = soft)\n");
        return active = false;
    }
    prepare_cache();  // (first: dkgl.cpp's first shader opens the game's own pack in that folder)
    // made here and let go, for the GPU thread to take (ensure_gl): a failure now means the software renderer, not a black screen
    if (!make_context()) {
        LOG("[gl] the GPU renderer couldn't start: the software renderer draws instead\n");
#ifdef TORONJA_DESKTOP
        desktop::message("This PC's graphics driver has no OpenGL 4.3, so the processor draws the game instead: it will be slow.\n\nA newer driver, from the maker of the graphics card, may have it.");
#endif
        return active = false;
    }
    GLint binary_formats = 0;
    glGetIntegerv(GL_NUM_PROGRAM_BINARY_FORMATS, &binary_formats);
    LOG("[gl] program binary formats: %d (0: Mesa has no shader cache here)\n", binary_formats);
    eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    LOG("[gl] renderer: the GPU, through OpenGL\n");
    return active = true;
}
bool metal_active() { return active; }
// Before the program ends: this file's threads that write to the card, stopped or done (at most half a second). A game closed while the
// old list's files were being renamed was a data abort: _exit takes the card's file system away first, and newlib's rename asks for it
// without a look at whether it's there (Switch 1, 2026-12-28).
void card_threads_close() {
    {
        std::lock_guard<std::mutex> lk(tidy_mu);
        tidy_stop = true;
    }
    for (int i = 0; i < 100; i++) {
        {
            std::lock_guard<std::mutex> lk(cw_mu);
            if (cw_q.empty() && !cw_busy) return;
        }
        svcSleepThread(5000000);
    }
}
// the end, on the thread that draws, once no other thread of this program runs: the GPU, the window and their memory given back
// (leave_switch.cpp: another program is going to use this process)
void switch_renderer_close() {
    active = false;
    if (egl_display == EGL_NO_DISPLAY) return;
#ifndef DKGL
    glFinish();
#endif
    eglMakeCurrent(egl_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (async_ctx != EGL_NO_CONTEXT) eglDestroyContext(egl_display, async_ctx);
    if (egl_context != EGL_NO_CONTEXT) eglDestroyContext(egl_display, egl_context);
    if (egl_surface != EGL_NO_SURFACE) eglDestroySurface(egl_display, egl_surface);
    eglTerminate(egl_display);
    egl_display = EGL_NO_DISPLAY;
}
const void *metal_vs_kernel(const ShaderProgram *, u32, const ShaderSetup &) { return nullptr; }  // vertex programs: on the CPU
void metal_poll() {}
bool metal_gpu_made(u32, u32) { return false; }
void metal_note_gpu_output(u32, u32) {}
void metal_display_transfer(u32, u32, u32, u32, u32) {}

void metal_flush(const RTConfig &rt, const MBatch &mb) {
    if (!active || mb.segs.empty() || !rt.color_addr || !pptr(rt.color_addr) || (rt.color_fmt & 0x80)) return;
    if (!ensure_gl()) return;
    const u64 flush_t0 = now_ns();
    make_fixed_objects();
    use_counter++;
    st_batches++;

    Target *c = get_target(rt.color_addr, rt.w, rt.h, rt.color_fmt & 7, false);
    // the depth buffer only if a draw tests or writes it, or the stencil (game Z3's blur passes run over its 512x400 depth buffer at 64x128,
    // 32x64 and 16x32 without either: each pass was a write-back of the big one and an upload of the small; log, 2026-11-21)
    bool uses_depth = false;
    for (const MSeg &seg : mb.segs)
        if (!(seg.ds->skip || seg.ds->shadow_mode || seg.ds->gas) && (seg.ds->depth_test || seg.ds->depth_write || seg.ds->stencil)) uses_depth = true;
    Target *d = uses_depth && rt.depth_addr && pptr(rt.depth_addr) ? get_target(rt.depth_addr, rt.w, rt.h, rt.depth_fmt, true) : nullptr;
    ensure_synced(c);
    if (d) ensure_synced(d);
    for (const MSeg &seg : mb.segs)
        if (!(seg.ds->skip || seg.ds->shadow_mode || seg.ds->gas)) prepare_depth_samples(*seg.ds);
    draw_q = full_q();
    if (dyn_on) {
        const DrawState *first = nullptr;
        bool depth_used = false;
        for (const MSeg &seg : mb.segs)
            if (!(seg.ds->skip || seg.ds->shadow_mode || seg.ds->gas)) {
                if (!first) first = seg.ds;
                depth_used |= seg.ds->stencil || seg.ds->depth_write || (seg.ds->depth_test && seg.ds->depth_func != 1);
            }
        if (first) draw_q = dyn_draw(c, d, *first, depth_used);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_for(c, d));

    // vertices and indices, the whole batch at once
    glBindVertexArray(vao);
    const Upload vb = stream(GL_ARRAY_BUFFER, mb.cverts.data(), (u32)(mb.cverts.size() * sizeof(OutVertex)), 16, vbo);
    static const u32 offs[7] = {0, 4 * 4, 8 * 4, 12 * 4, 22 * 4, 18 * 4, 16 * 4};
    for (u32 i = 0; i < 7; i++) glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(OutVertex), (const void *)(uintptr_t)(vb.off + offs[i]));
    indices.resize(mb.idx.size());
    for (size_t i = 0; i < mb.idx.size(); i++) indices[i] = mb.idx[i] & 0x7fffffffu;
    const Upload ib = stream(GL_ELEMENT_ARRAY_BUFFER, indices.data(), (u32)(indices.size() * 4), 4, ibo);

    // every segment's uniform blocks in one buffer: the vertex block (depth scale and offset), then the fragment block
    const u32 align = (u32)ubo_align;
    auto up = [&](u32 n) { return (n + align - 1) / align * align; };
    const u32 vs_size = up(sizeof(VsUni)), ps_max = up(sizeof(PsUni) + PS_EXTRA);
    ubo_data.resize((size_t)mb.segs.size() * (vs_size + ps_max));
    std::vector<u32> ps_sizes(mb.segs.size());
    static std::vector<FsPick> seg_pick;  // (what each draws with: fs_pick, shader_wait)
    seg_pick.assign(mb.segs.size(), FsPick{0, FS_OWN, 0});
    for (size_t i = 0; i < mb.segs.size(); i++) {
        const DrawState &ds = *mb.segs[i].ds;
        u8 *base = ubo_data.data() + i * (vs_size + ps_max);
        auto *vs = (VsUni *)base;
        memset(vs, 0, sizeof(VsUni));
        vs->draw[0] = ds.depth_scale;
        vs->draw[1] = ds.depth_offset;
        if (!(ds.skip || ds.shadow_mode || ds.gas)) seg_pick[i] = fs_pick(ds);
        ps_sizes[i] = fragment_uniforms(ds, base + vs_size, seg_pick[i].how == FS_UBER);
    }
    const Upload ub = stream(GL_UNIFORM_BUFFER, ubo_data.data(), (u32)ubo_data.size(), (u32)ubo_align, ubo);

    bool drew_color = false, drew_depth = false;
    GLuint last_prog = ~0u;
    for (size_t i = 0; i < mb.segs.size(); i++) {
        const MSeg &seg = mb.segs[i];
        const DrawState &ds = *seg.ds;
        if (ds.skip || ds.shadow_mode || ds.gas) {  // as on the Wii U: shadow maps and gas aren't drawn yet
            if (frame_log == 2) log_draw(ds, "CPU-shaded", 0, 0, ds.skip ? "nothing to draw (skip)" : ds.shadow_mode ? "shadow mode" : "gas");
            continue;
        }
        if (seg_pick[i].how == FS_SKIP) {
            if (frame_log == 2) log_draw(ds, "CPU-shaded", 0, 0, "its fragment shader isn't made yet");
            continue;
        }
        const GLuint prog = pick_pipeline(seg_pick[i], ds, 0, nullptr);
        if (!prog) {
            if (frame_log == 2) log_draw(ds, "CPU-shaded", 0, 0, "no program");
            continue;
        }
        if (frame_log == 2)
            log_draw(ds, seg_pick[i].how == FS_UBER ? "CPU-shaded (uber shader)" : seg_pick[i].how == FS_LIKE ? "CPU-shaded (a similar state's shader)" : "CPU-shaded",
                     0, 0, nullptr);
        if (prog != last_prog) {
            bind_pipeline(prog);
            last_prog = prog;
        }
        set_state(ds, d != nullptr);
        bind_textures(ds);
        const u32 off = (u32)(i * (vs_size + ps_max));
        ubo_slots[0].epoch = ubo_slots[1].epoch = ~0u;  // (gl_draw's blocks no longer bound)
        glBindBufferRange(GL_UNIFORM_BUFFER, 0, ub.buf, ub.off + off, sizeof(VsUni));
        glBindBufferRange(GL_UNIFORM_BUFFER, 1, ub.buf, ub.off + off + vs_size, ps_sizes[i]);
        glDrawElements(GL_TRIANGLES, seg.count, GL_UNSIGNED_INT, (const void *)(uintptr_t)(ib.off + seg.first * 4));
        st_draws++;
        st_tris += seg.count / 3;
        if (ds.color_write && ds.color_mask) drew_color = true;
        if (d && (ds.depth_write || (ds.stencil && ds.st_mask_w))) drew_depth = true;
        if (d && ds.stencil && ds.st_mask_w) d->st_zero = false;
    }
    if (drew_color) mark_drawn(c);
    if (drew_depth) mark_drawn(d);
    check_gl("a batch");
    flush_ns += now_ns() - flush_t0;
}

// ---------------------------------------------------------------- draws with the vertex program on the GPU
// A draw's vertex program as a GLSL vertex shader (shadergen's gen_vs_glsl, as on the Wii U), reading the game's vertex arrays as they lie in
// its memory: each array the draw reads is copied once, over the vertices its indices reach, and GL fetches every attribute from the copy in
// its own format (bytes, shorts, floats: PICA attributes are integers as they are, not normalized). Running the programs on the CPU was
// most of the GPU thread's time (log, 2026-11-21: ~5 of every 6 s). A draw that can't go this way (no shader) returns false and the CPU
// shades it, into the batch metal_flush draws.
int gl_test_mode();  // below: the test of vertex paths it is running (deko3d), -1 none
std::atomic<bool> vs_compare{false};  // the in-game menu's "Compare vertex shaders" (dk_compare_outputs)
std::unordered_set<u64> vs_compared;
void gl_compare_vertex(bool on) {
    vs_compare = on;
    LOG("[vs compare] %s\n", on ? "on: each vertex program met is compared with the CPU's once" : "off");
}
namespace {
struct VpShader {
    GLuint sh = 0;
    u32 inputs = 0;  // the input registers it reads
    std::string glsl;  // (gpu_vs = 2) for a dump when the check finds a difference
    bool checked = false;
    std::vector<u8> loop_ints;  // (deko3d) the integer registers its unrolled loops count to: unroll_loops
    std::string raw;  // (deko3d) its GLSL before dk_shape: for the test's other forms of it
    bool known = false;  // (deko3d) from known.txt, its stage made already: no text
};

std::unordered_map<u64, VpShader> vps;
GLuint hw_vao, hw_vbo, hw_ibo, hw_ubo;

#ifdef DKGL
extern "C" void *dkgl_vertex_storage(unsigned bytes);
GLuint fragment_for_check();  // below
// (the test) What the GPU's vertex shader makes of a draw's first vertices, beside what the CPU's made: the program again, writing its
// outputs to a storage buffer by gl_VertexID (deko3d has no transform feedback), drawn as points outside the screen. Once a program.
// one form of the program (dk_shape) drawn as points through dk_ck, its outputs to the storage buffer; how many fields differ from
// the CPU's (x, y, w, colour, coordinates; z is remapped), -1 not made
extern "C" int dkgl_uam_test(int flags);  // dkgl.cpp: switches of uam's Maxwell scheduling for the compiles until 0 (a test); 0 not set
int dk_check_form(const Gx2Draw &d, const VpShader &vp, u64 key, u32 minv, u32 maxv, int form, std::string &diff, float zs = 0, float zo = 0,
                  bool with_z = false, int uam_test = 0) {
    std::string src = dk_shape(vp.raw, form, d.entry, 0);
    if (uam_test) src += "// uam test " + std::to_string(uam_test) + "\n";  // (its own text: compiled, not found among those made before)
    const size_t main_at = src.find("void main() {");
    if (main_at == std::string::npos) return -1;
    src.insert(main_at, "layout(std430, binding = 0) buffer DkCheck { vec4 dkck[]; };\n"
                        "void dk_ck() { int i = gl_VertexID * 4; dkck[i] = gl_Position; dkck[i + 1] = vColor; dkck[i + 2] = vTc01; "
                        "dkck[i + 3] = vTc2w; gl_Position = vec4(4.0, 4.0, 0.0, 1.0); }\n");
    for (size_t at = src.find("vs_output();", main_at); at != std::string::npos; at = src.find("vs_output();", at + 20))
        src.insert(at + 12, " dk_ck();");
    const char *sp = src.c_str();
    const int was = dkgl_compile_inline;
    dkgl_compile_inline = 1;
    if (uam_test && !dkgl_uam_test(uam_test)) {
        dkgl_compile_inline = was;
        return -1;
    }
    const GLuint vs = glCreateShaderProgramv(GL_VERTEX_SHADER, 1, &sp);
    if (uam_test) dkgl_uam_test(0);
    dkgl_compile_inline = was;
    GLint ok = 0;
    if (vs) glGetProgramiv(vs, GL_LINK_STATUS, &ok);
    const GLuint fs = fragment_for_check();
    if (!ok || !fs) {
        if (vs) glDeleteProgram(vs);
        return -1;
    }
    GLuint pipe = 0;
    glGenProgramPipelines(1, &pipe);
    glUseProgramStages(pipe, GL_VERTEX_SHADER_BIT, vs);
    glUseProgramStages(pipe, GL_FRAGMENT_SHADER_BIT, fs);
    glBindProgramPipeline(pipe);
    pipe_valid = false;
    const u32 n = maxv - minv + 1;
    const float *gpu = (const float *)dkgl_vertex_storage(n * 64);
    u16 idx[4];
    for (u32 k = 0; k < d.check_n; k++) idx[k] = (u16)(d.check_idx[k] - minv);
    const Upload ib = stream(GL_ELEMENT_ARRAY_BUFFER, idx, sizeof idx, 4, hw_ibo);
    glDrawElementsBaseVertex(GL_POINTS, d.check_n, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)ib.off, 0);
    dkgl_wait();
    static const char *k_names[15] = {"x", "y", "w", "r", "g", "b", "a", "s0", "t0", "s1", "t1", "u2", "v2", "w2", "w2b"};
    static const int k_gpu[15] = {0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 14};
    static const int k_cpu[15] = {0, 1, 3, 8, 9, 10, 11, 12, 13, 14, 15, 22, 23, 16, 16};
    int bad = 0;
    for (u32 k = 0; k < d.check_n; k++) {
        const float *g4 = gpu + (size_t)idx[k] * 16, *c = (const float *)&d.check_out[k];
        if (with_z) {  // GL's clip z from the CPU's position, as the shader's position line makes it
            const float ez = 2.0f * (c[2] * zs + zo * c[3]) - c[3], gz = g4[2];
            if (!(fabsf(ez - gz) <= 1e-4f * std::max(1.0f, fabsf(c[3])))) {
                if (bad < 6) {
                    char t[64];
                    snprintf(t, sizeof t, " v%u.z %.6f/%.6f", d.check_idx[k], ez, gz);
                    diff += t;
                }
                bad++;
            }
        }
        for (int f = 0; f < 14; f++) {
            const float cv = c[k_cpu[f]], gv = g4[k_gpu[f]];
            if (!(fabsf(cv - gv) <= 0.02f * std::max(1.0f, fabsf(cv)))) {
                if (bad < 6) {
                    char t[64];
                    snprintf(t, sizeof t, " v%u.%s %.3f/%.3f", d.check_idx[k], k_names[f], cv, gv);
                    diff += t;
                }
                bad++;
            }
        }
    }
    glBindProgramPipeline(0);
    glDeleteProgramPipelines(1, &pipe);
    glDeleteProgram(vs);
    return bad;
}
// The in-game menu's "Compare vertex shaders" (a report): each vertex program met while it is on (the first 200), once, in the form
// drawn, on the GPU beside the CPU's result for its first vertices, z included: [vs compare] key entry: ok, or the fields that differ
// (CPU/GPU). Each is compiled there and then (a stutter each). For a game that draws right with the vertex programs on the CPU and
// wrong on the GPU (console, 2026-12-06: a ground missing in one game, textures wrong in another).
void dk_compare_outputs(const Gx2Draw &d, const VpShader &vp, u64 key, u32 minv, u32 maxv, float zs, float zo) {
    if (vp.raw.empty() || maxv - minv >= 65536 || vs_compared.size() >= 200 || !vs_compared.insert(key).second) return;
    std::string diff;
    const int form = dk_sel_form | (vp.raw.find("vs_rel(") != std::string::npos ? 8 : 0);
    const int bad = dk_check_form(d, vp, key, minv, maxv, form, diff, zs, zo, true);
    LOG("[vs compare] %016llx entry %u (%u vertices, form %d, precise %d): %s%s\n", (unsigned long long)key, d.entry, d.count, form,
        dk_precise, bad < 0 ? "not made" : bad == 0 ? "ok" : "DIFFERENT", bad > 0 ? diff.c_str() : "");
    if (bad <= 0) return;
    // the same program written and compiled other ways, to find which part uam's code gets wrong. 2026-12-06: some programs of one
    // game came out wrong with "precise" and with the other exact form, right without; every one came out right with uam's dual issue
    // off, and one more (texture coordinates) with Mesa 24's stall counts: both are now how uam always compiles. The test numbers are
    // uam_set_test's: 1 dual issue back on, 2 no operand reuse, 4 uam's own stall counts back.
    struct Variant {
        const char *name;
        int form, precise, uam_test;
    } k_vars[] = {{"precise", form, 1, 0},           {"without", form, 0, 0},
                  {"exact, other way", form, 2, 0},  {"precise, dual issue", form, 1, 1},
                  {"precise, no reuse", form, 1, 2}, {"precise, uam's stalls", form, 1, 4}};
    std::string line;
    const int was = dk_precise;
    for (const Variant &v : k_vars) {
        std::string vd;
        dk_precise = v.precise;
        const int vb = dk_check_form(d, vp, key, minv, maxv, v.form, vd, zs, zo, true, v.uam_test);
        line += std::string(" | ") + v.name + ": " + (vb < 0 ? "not made" : vb == 0 ? "ok" : std::to_string(vb) + vd);
    }
    dk_precise = was;
    LOG("[vs compare] %016llx other ways:%s\n", (unsigned long long)key, line.c_str());
}
// the test: a draw with floats of a program (its 1st, 16th, 128th and 1024th), what each form of its GLSL makes of the first
// vertices on the GPU beside what the CPU made: [dk form] key draw N: f<form> ok, or the fields that differ (CPU/GPU)
void dk_check_outputs(const Gx2Draw &d, const VpShader &vp, u64 key, u32 minv, u32 maxv) {
    static std::unordered_map<u64, u32> seen;
    if (vp.raw.empty() || maxv - minv >= 4096) return;
    if (!seen.count(key) && seen.size() >= 80) return;
    const u32 nth = ++seen[key];
    if (nth != 1 && nth != 16 && nth != 128 && nth != 1024) return;
    static const int k_forms[] = {0, 1, 4, 8, 16, 24, 9};
    std::string line;
    bool any_bad = false;
    for (int form : k_forms) {
        std::string diff;
        const int bad = dk_check_form(d, vp, key, minv, maxv, form, diff);
        char t[32];
        snprintf(t, sizeof t, " | f%d ", form);
        line += t;
        line += bad < 0 ? "not made" : bad == 0 ? "ok" : std::to_string(bad) + diff;
        any_bad |= bad != 0;
    }
    LOG("[dk form] %016llx draw %u (%u vertices):%s\n", (unsigned long long)key, nth, d.count, line.c_str());
    (void)any_bad;
}
#endif
u32 hw_enabled;  // the attribute arrays enabled on hw_vao
std::vector<u8> hw_vdata, hw_udata;

// rounds: (deko3d) how many times its loops are written out, UNROLL or UNROLL_MORE, the second under a key of its own
bool wide_form;  // the text vp_shader makes has uDraw.w, which narrows what is in perspective (gl_draw)
const VpShader &vp_shader(const Gx2Draw &d, u64 key, int rounds = 0) {
    auto it = vps.find(key);
    if (it != vps.end() && !(it->second.known && vs_compare)) return it->second;
#ifdef DKGL
    if (const auto k = known_vs.find(key); k != known_vs.end() && stage_made('v', key) && !vs_compare && switch_gpu_vs_mode() != 2) {
        VpShader &v = vps[key];
        v.inputs = k->second.inputs, v.loop_ints = k->second.loops;
        v.known = true, v.glsl = "// (its stage is made)";
        return v;
    }
#endif
    trace::Timer timed(trace::STEP, trace::S_VERTEX_TEXT);
    VpShader &v = vps[key] = {};
    u32 bools = 0;
    for (u32 i = 0; i < 16; i++)
        if (g.vs.b[i]) bools |= 1u << i;
    std::string glsl = gen_vs_glsl(d.prog, d.entry, bools, g.vs.i, d.slot_src, &v.inputs);
    shader_left_glsl(d.prog, d.entry, glsl);
    if (const u64 lr = shader_left_reads(d.prog, d.entry)) {  // (what it reads now, from the draws before: a check on the console)
        char vals[256];
        int n = 0;
        for (u32 c = 0; c < 64 && n < (int)sizeof vals - 32; c++)
            if ((lr >> c) & 1) n += snprintf(vals + n, sizeof vals - n, " t%u.%c=%g", c >> 2, "xyzw"[c & 3], shader_left[c >> 2][c & 3]);
        LOG("[gl] vertex program entry %u (%016llx) reads registers it never writes, as the programs before left them:%s\n", d.entry,
            (unsigned long long)key, vals);
    }
    if (glsl.empty()) {
        LOG("[gl] no GLSL for vertex program entry %u (%016llx): the CPU shades it\n", d.entry, (unsigned long long)key);
        return v;
    }
    glsl = for_gl(glsl, false);
    // y as the PICA has it, and clip depth as GL has it (see passthrough_vs)
    const std::string from = "gl_Position = vec4(p.x, -p.y, p.z * uDraw.x + uDraw.y * p.w, p.w);";
    const size_t p = glsl.find(from);
    if (p == std::string::npos) {
        LOG("[gl] gen_vs_glsl's position line has changed: the CPU shades vertex program entry %u\n", d.entry);
        return v;
    }
    glsl.replace(p, from.size(), wide_form ? "if (p.w != 1.0 && uDraw.w != 1.0) { float to = p.y * abs(uDraw.w); p.y = uDraw.w < 0.0 && abs(p.y) > 0.998 * p.w && abs(to) < p.w ? sign(p.y) * p.w : to; }\n"
                                             "    gl_Position = vec4(p.x, p.y, 2.0 * (p.z * uDraw.x + uDraw.y * p.w) - p.w, p.w);"
                                           : "gl_Position = vec4(p.x, p.y, 2.0 * (p.z * uDraw.x + uDraw.y * p.w) - p.w, p.w);");
#ifndef DKGL
    if (const size_t pp = glsl.find("    vec4 p = vec4("); dk_precise && pp != std::string::npos) glsl.insert(pp + 4, "precise ");  // (dk_vertex_text.h's dk_precise_position)
#endif
#ifdef DKGL
    // (the longer form isn't put there: the start would shape its text as the usual one. It is found by its name, dk_names)
    if (rounds > UNROLL) on_card_vs.insert(key);
    remember_on_card('v', key, glsl);  // (as it is before dk_vertex_glsl: the next start shapes it as that build does)
    glsl = dk_vertex_glsl(glsl, v.loop_ints, &v.raw, d.entry, key, rounds ? rounds : UNROLL);
    if (glsl.empty()) return v;
    if (known_vs.emplace(key, KnownVs{v.inputs, v.loop_ints}).second) {
        char part[48];
        snprintf(part, sizeof part, "v %016llx %x", (unsigned long long)key, v.inputs);
        std::string line = part;
        for (const u8 i : v.loop_ints) line += " " + std::to_string(i);
        known_put((line + " .\n").c_str());
    }
#endif
    v.glsl = glsl;
    vp_count = vps.size();
    if (switch_gpu_vs_mode() == 2) {  // on the card before Mesa sees it: a crash in the compiler leaves the shader it was
        char path[96];
        snprintf(path, sizeof path, CARD "/3ds-nx/vs_%016llx.glsl", (unsigned long long)key);
        if (FILE *f = fopen(path, "w")) {
            fputs(glsl.c_str(), f);
            fclose(f);
        }
        v.sh = compile(GL_VERTEX_SHADER, glsl, "vertex program (for the check)");  // transform feedback's program, in check_vertices
    }
    return v;
}

struct VsHwUni {
    float f[96][4];
    float draw[4];
    s32 ints[4][4];
    float left[16][4];  // uLeft, in the shaders that have it: the temporaries as the draws before left them (shader_left)
};

// gpu_vs = 2: what the GPU makes of a draw's first vertices, beside what the CPU made (d.check_*), through transform feedback: position,
// colour and the first texture coordinates. A difference logs the attributes and writes the shader's GLSL to the card.
void check_vertices(const Gx2Draw &d, const DrawState &ds, VpShader &vp, u64 key, u32 minv) {
    vp.checked = true;
    GLuint tp = glCreateProgram();
    glAttachShader(tp, vp.sh);
    static const char *vars[] = {"gl_Position", "vColor", "vTc01"};
    glTransformFeedbackVaryings(tp, 3, vars, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(tp);
    GLint ok = 0;
    glGetProgramiv(tp, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetProgramInfoLog(tp, sizeof log, nullptr, log);
        LOG("[gl check] %016llx: no transform feedback program: %s\n", (unsigned long long)key, log);
        glDeleteProgram(tp);
        return;
    }
    static GLuint tfb, tib;
    if (!tfb) glGenBuffers(1, &tfb), glGenBuffers(1, &tib);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, tfb);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 4 * 12 * 4, nullptr, GL_STREAM_READ);
    u16 idx[4];
    for (u32 k = 0; k < d.check_n; k++) idx[k] = (u16)d.check_idx[k];
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, tib);  // (into hw_vao, whose attributes are this draw's)
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, GL_STREAM_DRAW);
    glUseProgram(tp);
    pipe_valid = false;
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginTransformFeedback(GL_POINTS);
    glDrawElementsBaseVertex(GL_POINTS, d.check_n, GL_UNSIGNED_SHORT, nullptr, -(GLint)minv);
    glEndTransformFeedback();
    glDisable(GL_RASTERIZER_DISCARD);
    float out[4][12] = {};
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof out, out);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, hw_ibo);
    glDeleteProgram(tp);
    check_gl("a vertex check");
    // the GPU's position back as the CPU's: y as it is, z from GL's clip depth (gl_draw's rewrite), w as it is
    const float scale = ds.depth_scale, offset = ds.depth_offset;
    float worst = 0;
    for (u32 k = 0; k < d.check_n; k++) {
        const float *gp = out[k], *cp = (const float *)&d.check_out[k];
        // depth: GL's clip z from the CPU's position, as gl_draw's rewrite makes it
        const float cz = 2.0f * (cp[2] * scale + offset * cp[3]) - cp[3];
        const float gpu[12] = {gp[0], gp[1], gp[2], gp[3], gp[4], gp[5], gp[6], gp[7], gp[8], gp[9], gp[10], gp[11]};
        const float cpu[12] = {cp[0], cp[1], cz, cp[3], std::min(std::fabs(cp[8]), 1.0f), std::min(std::fabs(cp[9]), 1.0f),
                               std::min(std::fabs(cp[10]), 1.0f), std::min(std::fabs(cp[11]), 1.0f), cp[12], cp[13], cp[14], cp[15]};
        for (u32 i = 0; i < 12; i++) worst = std::max(worst, std::fabs(gpu[i] - cpu[i]) / std::max(1.0f, std::fabs(cpu[i])));
        LOG("[gl check] %016llx v%u: (depth scale %.4f offset %.4f, z as GL's clip z)\n", (unsigned long long)key, d.check_idx[k], scale, offset);
        LOG("[gl check] %016llx v%u: CPU pos %.3f %.3f %.3f %.3f col %.2f %.2f %.2f %.2f tc %.3f %.3f %.3f %.3f\n", (unsigned long long)key,
            d.check_idx[k], cpu[0], cpu[1], cpu[2], cpu[3], cpu[4], cpu[5], cpu[6], cpu[7], cpu[8], cpu[9], cpu[10], cpu[11]);
        LOG("[gl check] %016llx v%u: GPU pos %.3f %.3f %.3f %.3f col %.2f %.2f %.2f %.2f tc %.3f %.3f %.3f %.3f\n", (unsigned long long)key,
            d.check_idx[k], gpu[0], gpu[1], gpu[2], gpu[3], gpu[4], gpu[5], gpu[6], gpu[7], gpu[8], gpu[9], gpu[10], gpu[11]);
    }
    LOG("[gl check] %016llx entry %u: %s (worst %.4f)\n", (unsigned long long)key, d.entry, worst < 0.01f ? "the same" : "DIFFERENT", worst);
    if (worst < 0.01f) return;
    // what the draw gave the shader: each input register, its attribute and that attribute's layout, and the CPU's input values
    for (u32 r = 0; r < 16; r++) {
        if (!(vp.inputs >> r & 1)) continue;
        s32 a = -1;
        for (u32 i = 0; i <= d.in_maxi; i++)
            if (((d.in_map >> (4 * i)) & 0xf) == r) a = i < d.num_attr ? (s32)i : -1;
        const V4 &in = d.check_in[0][r < 16 ? (a >= 0 ? a : 0) : 0];
        if (a < 0) {
            LOG("[gl check]   v%u: no attribute\n", r);
            continue;
        }
        const Gx2Attr &at = d.attr[a];
        LOG("[gl check]   v%u: attribute %d fmt %u x%u offset %u stride %u%s, CPU's input %.3f %.3f %.3f %.3f\n", r, a, at.fmt, at.elems, at.offset,
            at.stride, at.is_default ? " (default)" : "", in.v[0], in.v[1], in.v[2], in.v[3]);
    }
    char path[96];
    snprintf(path, sizeof path, CARD "/3ds-nx/vs_%016llx.glsl", (unsigned long long)key);
    if (FILE *f = fopen(path, "w")) {
        fputs(vp.glsl.c_str(), f);
        fclose(f);
        LOG("[gl check]   its GLSL: %s\n", path);
    }
}
}  // namespace

void gl_set_effects(bool on) { effects_on = on; }
// switch.txt's shader_wait and shader_wait_ms, the menu's "Shader compile": read at each draw, so a change holds from the next one
void gl_set_shader_wait(int method, int ms) {
    wait_method = std::clamp(method, 0, 4);
    wait_ms = std::clamp(ms, 1, 100);
}
bool menu_is_open;
void gl_menu_open(bool open) { menu_is_open = open; }
void gl_set_scale(u32 handheld, u32 docked) {
    want_handheld = std::clamp<u32>(handheld, 1, 9);
    want_docked = std::clamp<u32>(docked, 1, 9);
}
u32 gl_res_scale() { return res_scale; }

// A texture that is a piece of the memory of colour targets the GPU drew after memory was last written: a game samples the six
// 64x64 faces of a 64x384 target it draws every frame, and a 64x32 piece of its glow's 256x128 one; each was the target read from
// the GPU (drained), the texture decoded and uploaded, and the target brought back from memory at its next draw: 130 to 190 times a
// second, its fights at 33 to 46 fps with the GPU thread at 97% (console log, 2026-12-08). The texture becomes a target of its own
// over that memory, brought up to date on the GPU from the ones drawn (ensure_synced: alias_blit, by the 8x8 tiles of memory they
// share), and is sampled as one. Only when every such target is a colour one of the texture's format with its tiles in line. Null: not
// such a piece. (pix: the format as a texture's; a display transfer's input is one too, metal_defer_transfer)
constexpr s8 k_tex_pix[5] = {0, 1, 3, 2, 4};
Target *piece_target(u32 addr, u32 w, u32 h, s32 pix) {
    if (((w | h) & 7) || !w || !h || w > 1024 || h > 1024) return nullptr;
    bool any = false;
    u32 fmt = 0;
    for (auto &o : targets) {
        if (o->depth || !o->gpu_newer) continue;
        const u32 bpp = color_bpp(o->fmt);
        if (!overlaps(o->addr, o->bytes, addr, w * h * bpp)) continue;
        if ((s32)cbuf_to_pixfmt(o->fmt) != pix || ((o->w | o->h) & 7) || ((s64)addr - (s64)o->addr) % (s64)(64 * bpp)) return nullptr;
        any = true, fmt = o->fmt;
    }
    if (!any) return nullptr;
    // (a depth target the GPU drew over it too: not this way; nor a ninth over the same memory, which would have get_target drop one
    // that a draw being set up may hold)
    u32 n = 0;
    bool have = false;
    for (auto &o : targets) {
        const bool over = overlaps(o->addr, o->bytes, addr, w * h * color_bpp(fmt));
        if (o->depth) {
            if (o->gpu_newer && over) return nullptr;
            continue;
        }
        have |= o->addr == addr && o->w == w && o->h == h && o->fmt == fmt;
        n += over;
    }
    if (!have && n >= 8) return nullptr;
    Target *t = get_target(addr, w, h, fmt, false);
    ensure_synced(t);
    state_valid = pipe_valid = false;
    return t;
}

bool gl_target_as_texture(u32 addr, u32 w, u32 h, u32 tex_fmt) {
    if (!active || !gl_ready) return false;
    bool padded, as_colour;
    u32 above;
    if (target_at(addr, w, h, tex_fmt, &padded, &as_colour, &above)) return true;
    if (Target *t = effects_on && tex_fmt <= 4 ? piece_target(addr, w, h, k_tex_pix[tex_fmt]) : nullptr) {
        static u64 made;
        if (made++ < 8)
            LOG("[gl] texture %08x %ux%u format %u is a piece of targets the GPU drew: a target of its own, brought up to date on the GPU\n", addr, w, h,
                tex_fmt);
        piece_targets++;
        if (target_at(addr, w, h, tex_fmt, &padded, &as_colour, &above)) return true;
    }
    // not one to sample as it is, over a target the GPU drew: written back, decoded and uploaded (raster.cpp). Which, the first few times
    static int logged;
    if (logged < 16)
        for (auto &t : targets)
            if (t->gpu_newer && overlaps(t->addr, t->bytes, addr, w * h)) {
                LOG("[gl] texture %08x %ux%u format %u over %s target %08x %ux%u format %u: through memory\n", addr, w, h, tex_fmt,
                    t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt);
                logged++;
                break;
            }
    return false;
}

// ---------------------------------------------------------------- 60 fps: an in-between frame for a game that runs at 30
// The per-game option "60 fps" (off unless chosen). While it is on, each frame's draws with the vertex program on the GPU are kept as
// they were made: the draw, its state, its vertex and index bytes, the vertex program's uniforms; with the clears and the display
// transfers between them. A frame ends at each display transfer to the top screen. When the game holds a steady 30 (frontend_switch.cpp
// decides), the top screen's last frame is drawn a second time into targets of our own (twins), at the VBlank where the game shows it:
// each draw matched to the same draw of the frame before gets the rigid transforms in its uniforms halfway between the two
// (fps60_blend.h), the rest as it was. That picture is shown first and the game's own a VBlank later: 60 pictures a second, one VBlank
// later than without the option. Only what lies between the top screen's target's last clear and its transfer is drawn again; a frame
// in which anything else wrote that target or its depth buffer (a draw the CPU shaded, a copy, memory: each Target's version tells) is
// shown as the game made it, and so is the bottom screen.
extern u32 g_texcache_erased, g_shader_cache_flushes;  // texture.cpp, shader.cpp: entries freed (a kept draw's pointers may be gone)
std::atomic<bool> f60_want{false};  // the option (gl_fps60_set, any thread)
namespace {
bool f60_replaying;  // drawing a kept frame again: nothing recorded, logged or marked
enum : u8 { F60_DRAW, F60_FILL, F60_XFER };
struct F60Draw {
    Gx2Draw d;
    DrawState ds;
    float f[96][4];
    bool b[16];
    u8 i[4][4];
    V4 def[16];
    float left[16][4];
    u32 v_off, v_len, i_off;
    u64 key;          // what it is matched by in the frame before: the program, the arrays, the target
    u64 loose;        // the same without where its arrays are (a game that writes them anew each frame alternates two places)
    bool replayable;  // not a geometry shader's or an outline's (they read memory of their own)
    // The render targets it samples. By the time it is drawn again the game may have drawn something else into them: a frame whose glow
    // was laid over it came out burnt, with a ghost of the next one (2026-12-16). So what it sampled is kept as it was (F60Frame::snaps);
    // the target it draws into, sampled too, is the twin.
    struct Sampled {
        u64 uid = 0, version = 0;  // uid 0: a texture of the game's, or none
        int snap = -1;             // -1: not kept
        bool self = false, padded = false;
        u32 h = 0, above = 0;
    } samp[3];
};
struct F60Snap {
    GLuint tex = 0;
    u32 w = 0, h = 0;  // in texels
    u64 uid = 0, version = 0;
    u32 tex_h = 0, above = 0;
};
struct F60Op {
    u8 kind;
    u64 c_uid, c_v0, c_v1;  // the colour target (a draw), the target (a fill), the source (a transfer); its version before and after
    u64 d_uid, d_v0, d_v1;  // a draw's depth target
    u32 w, h, fmt;          // the target's kind (a twin is made of it); a draw's depth target's format in dfmt
    u32 dfmt;
    bool depth;
    u32 draw;               // a draw: in F60Frame::draws
    u8 pat[12];             // a fill: its pixel, rows (row1 <= row0: the whole target)
    u32 row0, row1;
    u32 out_paddr, out_w0, out_h0, out_w, out_h;  // a transfer (row0: its first row in the source)
    bool flip, linear;
};
struct F60Frame {
    std::vector<F60Op> ops;
    std::vector<F60Draw> draws;
    std::vector<u8> bytes;  // the draws' vertex and index bytes
    bool full = false;      // more than kept: not drawn again
    std::vector<F60Snap> snaps;  // the targets its draws sampled (the first `snapped`; the rest are textures to use again)
    u32 snapped = 0;
    u32 tex_gen = 0, prog_gen = 0, scale = 0, swaps = 0;
    u64 seq = 0, closed_at = 0;  // its number; the VBlank its top-screen transfer came at
};
F60Frame f60_frames[4];
int f60_cur = 0, f60_last = -1, f60_prev = -1, f60_older = -1;  // being recorded; the last one ended; the two before it
u64 f60_seq, f60_stereo_until;
// the replay's inputs, read by gl_draw
const F60Draw *f60_rep;
const u8 *f60_rep_bytes;
const F60Snap *f60_rep_snaps;
Target *f60_rep_c, *f60_rep_dt;
// what gl_present shows on the top screen once, in place of the game's image: one of these pictures (f60_show; -1 none)
constexpr int F60_PICS = 4, F60_HELD = 3;  // 0 to 2 in-between pictures; 3 a frame of the game's kept to be shown a VBlank late
struct F60Pic {
    GLuint tex = 0;
    u32 w = 0, h = 0;                    // the texture's
    u32 out_w = 0, out_h = 0, scale = 0;  // the display image's, as gl_present reads it
    u32 pixel0 = 0, line0 = 0;
    bool flip = false;
} f60_pics[F60_PICS];
int f60_show = -1;
F60Pic &f60_pic(int slot, u32 w, u32 h);  // its texture made, or made again at that size
// for the log
u32 f60_made, f60_not[16], f60_draw_fail;
u64 f60_draws, f60_matched, f60_blended;

inline u64 f60_mix(u64 h, u64 v) { return (h ^ v) * 0x100000001b3ull + (h >> 29); }

void f60_reset_frames() {
    for (auto &f : f60_frames) {
        f.ops.clear(), f.draws.clear(), f.bytes.clear();
        f.full = false, f.snapped = 0;
    }
    f60_cur = 0, f60_last = f60_prev = f60_older = -1;
    f60_show = -1;
}

F60Frame &f60_frame() {
    F60Frame &F = f60_frames[f60_cur];
    if (F.ops.empty()) F.tex_gen = g_texcache_erased, F.prog_gen = g_shader_cache_flushes, F.scale = res_scale;
    return F;
}

bool f60_unit_texture(u32 unit, GLuint *id) {
    if (!f60_rep) return false;
    const auto &x = f60_rep->samp[unit];
    if (!x.uid) return false;
    if (!x.self) *id = f60_rep_snaps[x.snap].tex;
    else *id = x.padded ? padded_texture(*f60_rep_c, x.h, x.above) : f60_rep_c->tex;
    return true;
}

// The targets that were sent to the top screen at the last frames: the ones whose draws are drawn again
bool f60_top_target(u64 uid) {
    for (int i : {f60_last, f60_prev})
        if (i >= 0 && !f60_frames[i].ops.empty() && f60_frames[i].ops.back().c_uid == uid) return true;
    return false;
}
// What a unit sampled, kept in frame F. -1: no room
int f60_snapshot(F60Frame &F, const SampledTarget &u) {
    const u32 w = u.t->w * res_scale, h = u.h * res_scale, above = u.padded ? u.above : ~0u;
    for (u32 i = 0; i < F.snapped; i++) {
        const F60Snap &x = F.snaps[i];
        if (x.uid == u.t->uid && x.version == u.t->version && x.tex_h == u.h && x.above == above) return (int)i;
    }
    if (F.snapped >= 12) return -1;
    if (F.snapped == F.snaps.size()) F.snaps.emplace_back();
    F60Snap &x = F.snaps[F.snapped];
    if (!x.tex || x.w != w || x.h != h) {
        GLint unit;
        glGetIntegerv(GL_ACTIVE_TEXTURE, &unit);
        if (x.tex) glDeleteTextures(1, &x.tex);
        glGenTextures(1, &x.tex);
        glActiveTexture(GL_TEXTURE11);  // (as padded_texture: a unit no draw uses)
        glBindTexture(GL_TEXTURE_2D, x.tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glActiveTexture((GLenum)unit);
        x.w = w, x.h = h;
    }
    glCopyImageSubData(u.tex, GL_TEXTURE_2D, 0, 0, 0, 0, x.tex, GL_TEXTURE_2D, 0, 0, 0, 0, (GLsizei)w, (GLsizei)h, 1);
    x.uid = u.t->uid, x.version = u.t->version, x.tex_h = u.h, x.above = above;
    return (int)F.snapped++;
}

// gl_draw's, after the draw: c and dt as they were before it (versions cv, dv)
void f60_record_draw(const Gx2Draw &d, const DrawState &ds, const u8 *ip, Target *c, u64 cv, Target *dt, u64 dv) {
    F60Frame &F = f60_frame();
    if (F.full) return;
    const u32 ibytes = d.indexed ? d.count * (d.index_u16 ? 2 : 1) : 0;
    if (F.draws.size() >= 6000 || F.bytes.size() + hw_vdata.size() + ibytes > (24u << 20)) {
        F.full = true;
        return;
    }
    F60Op op{};
    op.kind = F60_DRAW;
    op.c_uid = c->uid, op.c_v0 = cv, op.c_v1 = c->version;
    if (dt) op.d_uid = dt->uid, op.d_v0 = dv, op.d_v1 = dt->version, op.dfmt = dt->fmt;
    op.w = c->w, op.h = c->h, op.fmt = c->fmt;
    op.draw = (u32)F.draws.size();
    F.draws.emplace_back();
    F60Draw &r = F.draws.back();
    r.d = d;
    r.d.check_n = 0;
    r.d.ds = nullptr;
    r.ds = ds;
    r.replayable = !d.gs && !d.points && !d.outline_color && !d.outline_thick;
    memcpy(r.f, g.vs.f, sizeof r.f);
    memcpy(r.b, g.vs.b, sizeof r.b);
    memcpy(r.i, g.vs.i, sizeof r.i);
    memcpy(r.def, g.default_attr, sizeof r.def);
    memcpy(r.left, shader_left, sizeof r.left);
    r.v_off = (u32)F.bytes.size(), r.v_len = (u32)hw_vdata.size();
    F.bytes.insert(F.bytes.end(), hw_vdata.begin(), hw_vdata.end());
    r.i_off = (u32)F.bytes.size();
    if (ibytes) F.bytes.insert(F.bytes.end(), ip, ip + ibytes);
    u64 k = f60_mix(f60_mix(f60_mix(0xcbf29ce484222325ull, (u64)(uintptr_t)d.prog), d.entry), (u64)d.base << 32 | d.count);
    k = f60_mix(f60_mix(f60_mix(k, (u64)d.first << 32 | d.index_addr), (u64)d.num_attr << 32 | d.attr[0].stride), c->uid);
    r.key = k;
    r.loose = f60_mix(f60_mix(f60_mix(0x84222325ull, (u64)(uintptr_t)d.prog), (u64)d.entry << 32 | d.count), (u64)d.num_attr << 32 | d.attr[0].stride);
    r.loose = f60_mix(f60_mix(r.loose, c->uid), (u64)ds.tex[0].w << 48 | (u64)ds.tex[0].h << 32 | ds.tex[0].fmt);
    const bool top = f60_top_target(c->uid);
    for (int k = 0; k < 3; k++) {
        const SampledTarget &u = sampled_units[k];
        if (!ds.need_shade || !ds.need_tex[k] || !u.t || u.tex == black_tex) continue;
        auto &x = r.samp[k];
        x.uid = u.t->uid, x.version = u.t->version, x.padded = u.padded, x.h = u.h, x.above = u.above;
        x.self = u.t == c;
        if (!x.self && top) x.snap = f60_snapshot(F, u);
    }
    F.ops.push_back(op);
}

// clear_target_rows': v0, the target's version before the clear
void f60_record_fill(const Target &t, const u8 *pat, u32 row0, u32 row1, u64 v0) {
    F60Frame &F = f60_frame();
    if (F.full) return;
    F60Op op{};
    op.kind = F60_FILL;
    op.c_uid = t.uid, op.c_v0 = v0, op.c_v1 = t.version;
    op.w = t.w, op.h = t.h, op.fmt = t.fmt, op.depth = t.depth;
    memcpy(op.pat, pat, sizeof op.pat);
    op.row0 = row0, op.row1 = row1;
    F.ops.push_back(op);
}

// metal_defer_transfer's, a transfer to a screen done on the GPU. One to the top screen ends the frame.
void f60_record_xfer(const Target &src, u32 row0, u32 out_paddr, u32 out_w0, u32 out_h0, u32 out_w, u32 out_h, bool flip, bool linear) {
    F60Frame &F = f60_frame();
    F60Op op{};
    op.kind = F60_XFER;
    op.c_uid = src.uid, op.c_v0 = op.c_v1 = src.version;
    op.w = src.w, op.h = src.h, op.fmt = src.fmt;
    op.row0 = row0, op.out_paddr = out_paddr, op.out_w0 = out_w0, op.out_h0 = out_h0, op.out_w = out_w, op.out_h = out_h;
    op.flip = flip, op.linear = linear;
    F.ops.push_back(op);
    if (std::max(out_w, out_h) <= 340) return;  // (the bottom screen's 320x240: the frame goes on)
    const u32 sw = kernel::gsp_swaps(0);
    const int eye = kernel::gsp_eye_of(out_paddr, out_w0 * out_h0 * 2);
    if (eye == 2) {
        // the other eye's picture, which nothing shows (one eye off, or while its pass can't be left out): nothing of it is kept
        F.ops.clear(), F.draws.clear(), F.bytes.clear();
        F.full = false, F.snapped = 0;
        return;
    }
    // Which eye it is not being known: two top-screen transfers between two swaps are an image for each, and a frame would be matched
    // with the other eye's. Not drawn again while that lasts. (Known, they are two frames: one done just after a VBlank, the next just
    // before the following. Taken for two eyes, one game at 60 had no frame in between for minutes: console log, 2026-12-16.)
    if (!eye && f60_last >= 0 && f60_frames[f60_last].swaps == sw) f60_stereo_until = g_frame + 120;
    F.swaps = sw, F.seq = ++f60_seq, F.closed_at = g_frame;
    f60_older = f60_prev, f60_prev = f60_last, f60_last = f60_cur;
    for (int i = 0; i < 4; i++)
        if (i != f60_last && i != f60_prev && i != f60_older) f60_cur = i;
    F60Frame &n = f60_frames[f60_cur];
    n.ops.clear(), n.draws.clear(), n.bytes.clear();
    n.full = false, n.snapped = 0;
}

// Which draw of P each draw of N was in the frame before (-1: none). By what is drawn (key); of several alike (a row of trees, coins,
// enemies of a kind) the one whose uniforms are nearest, as one of them gone or the order changed would pair each with its neighbour.
// What is left over, by the looser key, in order, where both frames have as many.
std::vector<int> f60_pair;
void f60_pair_up(const F60Frame &P, const F60Frame &N) {
    static std::unordered_map<u64, std::pair<std::vector<int>, std::vector<int>>> groups;  // a key's draws in P and in N
    static std::vector<char> used;
    auto apart = [&](int p, int n) {
        const float *a = &P.draws[p].f[0][0], *b = &N.draws[n].f[0][0];
        float d = 0;
        for (int i = 0; i < 96 * 4; i++) {
            const float x = std::fabs(a[i] - b[i]);
            d += x < 1e6f ? x : 1e6f;  // (and not a number's comparison is false: far)
        }
        return d;
    };
    f60_pair.assign(N.draws.size(), -1);
    used.assign(P.draws.size(), 0);
    groups.clear();
    for (size_t i = 0; i < P.draws.size(); i++) groups[P.draws[i].key].first.push_back((int)i);
    for (size_t i = 0; i < N.draws.size(); i++) groups[N.draws[i].key].second.push_back((int)i);
    struct Near {
        float d;
        int p, n;
    };
    static std::vector<Near> near;
    for (auto &[key, g] : groups) {
        const auto &[ps, ns] = g;
        if (ps.empty() || ns.empty()) continue;
        if ((ps.size() == 1 && ns.size() == 1) || ps.size() * ns.size() > 1024) {
            for (size_t i = 0; i < std::min(ps.size(), ns.size()); i++) f60_pair[ns[i]] = ps[i], used[ps[i]] = 1;
            continue;
        }
        near.clear();
        for (int p : ps)
            for (int n : ns) near.push_back({apart(p, n), p, n});
        std::stable_sort(near.begin(), near.end(), [](const Near &a, const Near &b) { return a.d < b.d; });
        for (const Near &x : near)
            if (f60_pair[x.n] < 0 && !used[x.p]) f60_pair[x.n] = x.p, used[x.p] = 1;
    }
    groups.clear();
    for (size_t i = 0; i < P.draws.size(); i++)
        if (!used[i]) groups[P.draws[i].loose].first.push_back((int)i);
    for (size_t i = 0; i < N.draws.size(); i++)
        if (f60_pair[i] < 0) groups[N.draws[i].loose].second.push_back((int)i);
    for (auto &[key, g] : groups)
        if (g.first.size() == g.second.size())
            for (size_t i = 0; i < g.first.size(); i++) f60_pair[g.second[i]] = g.first[i];
}
}  // namespace

bool gl_wants_check(const Gx2Draw &d) {
#ifdef DKGL
    if (active && vs_compare && vs_compared.size() < 200)  // (the menu's compare: each program's first draw)
        return !vs_compared.count((vs_variant_key(d.prog, d.entry, g.vs.b, d.slot_src) ^ shader_left_tag(d.prog, d.entry)));
    if (active && dkgl_test) {  // (the test: a draw with floats of each program once, what the CPU read and made beside what the GPU is given)
        bool floats = false;
        for (u32 a = 0; a < d.num_attr; a++) floats |= !d.attr[a].is_default && d.attr[a].elems && d.attr[a].stride && (d.attr[a].fmt & 3) == 3;
        if (!floats) return false;
        return true;  // (every one: dk_check_outputs picks its draws)
    }
#endif
    if (!active || switch_gpu_vs_mode() != 2) return false;
    const u64 key = (vs_variant_key(d.prog, d.entry, g.vs.b, d.slot_src) ^ shader_left_tag(d.prog, d.entry));
    auto it = vps.find(key);
    return it == vps.end() || !it->second.checked;
}

bool gl_draw(const Gx2Draw &d) {
    if (!active || switch_gpu_vs_mode() == 0) return false;
    const DrawState &ds0 = *d.ds;
    if (ds0.skip || ds0.shadow_mode || ds0.gas || !ds0.rt.color_addr || !pptr(ds0.rt.color_addr) || (ds0.rt.color_fmt & 0x80)) {
        if (frame_log == 2)
            log_draw(ds0, "GPU-shaded", d.count, 0, ds0.skip ? "nothing to draw (skip)" : ds0.shadow_mode ? "shadow mode" : ds0.gas ? "gas" : "no colour target");
        return true;
    }
    if (!ensure_gl()) return false;
    // usually the same vertex program as the last draw
    static struct {
        const ShaderProgram *prog = nullptr;
        u32 entry = ~0u;
        bool b[16];
        s8 slots[24];
        u64 key, own;  // the form this draw uses, and the program's own
    } vk;
    if (vk.prog != d.prog || vk.entry != d.entry || memcmp(vk.b, g.vs.b, sizeof vk.b) || memcmp(vk.slots, d.slot_src, sizeof vk.slots)) {
        vk.prog = d.prog;
        vk.entry = d.entry;
        memcpy(vk.b, g.vs.b, sizeof vk.b);
        memcpy(vk.slots, d.slot_src, sizeof vk.slots);
        vk.own = (vs_variant_key(d.prog, d.entry, g.vs.b, d.slot_src) ^ shader_left_tag(d.prog, d.entry));
    }
    // (more of the scene at the sides, pica.h's widen_of: a form of each program that has it, so that nobody else's shaders change)
    static constexpr u64 k_wide_form = 0x776964657231363aull;
    wide_form = widen_on.load(std::memory_order_relaxed) || (ds0.across & 1);  // (read once: the menu changes it from another thread)
    const u64 own = vk.own ^ (wide_form ? k_wide_form : 0);
    vk.key = own;
    VpShader *vpp = const_cast<VpShader *>(&vp_shader(d, vk.key));
#ifdef DKGL
    // A loop that counts further than it is written out: the program's longer form. A game whose models go round five times had them all
    // shaded by the CPU, 390000 triangles a second on its title screen: half of a Switch 2's thread, more than a Switch has (2026-12-20).
    for (u8 k : vpp->loop_ints)
        if (const s32 n = (s32)g.vs.i[k][0]; n >= UNROLL && n < UNROLL_MORE) {
            vk.key = own ^ 0x6c6f6f7073313600ull;
            vpp = const_cast<VpShader *>(&vp_shader(d, vk.key, UNROLL_MORE));
            break;
        }
#endif
    VpShader &vp = *vpp;
    if (vp.glsl.empty()) {
        hw_fallbacks++;
        return false;
    }
#ifdef DKGL
    // A test, 10 s of each in turn, its number beside the frame rate: which kind of draw comes out wrong with the GPU's vertex
    // shaders under deko3d, 10 s each (dkgl.txt: test = 1). 1: draws with an array of floats on the CPU; the rest on the GPU, with
    // 2: an array for each input given none (no constant attributes), 3: 16-bit indices from 0 for every draw, 4: programs with a
    // loop on the CPU, 5: nothing else (as without the test).
    // Draws with an array of floats (game K's 2D and particles) come out wrong at random with the GPU's vertex shaders under deko3d,
    // and right with the CPU's (console, 2026-11-24): the CPU shades them. dkgl.txt's test = 1 has them go to the GPU with an array
    // for each input they give none for (2), and that with the programs that have a loop left to the CPU (3); 1 is the CPU's.
    const int test = gl_test_mode();
    bool floats = false;
    for (u32 a = 0; a < d.num_attr; a++) floats |= !d.attr[a].is_default && d.attr[a].elems && d.attr[a].stride && (d.attr[a].fmt & 3) == 3;
    // That was the library's base vertex (never a vertex offset since: dkgl.cpp), not the floats: with them on the CPU, 81000 of a
    // level's 86000 draws a second were, and the game stayed at 20 fps where OpenGL kept 30 (console, 2026-12-03). The GPU shades
    // them now; dkgl.txt's cpu_floats = 1 has the CPU do it again.
    if ((floats && (test == 1 || (test < 0 && dkgl_cpu_floats))) || (test == 4 && !vp.loop_ints.empty())) {
        hw_fallbacks++;
        return false;
    }
    if (floats) {  // a float input whose stride or place in the vertex isn't a multiple of 4: the GPU reads it aligned (each kind once)
        static std::unordered_set<u64> odd_seen;
        for (u32 a = 0; a < d.num_attr; a++) {
            const auto &at = d.attr[a];
            if (at.is_default || !at.elems || !at.stride || (at.fmt & 3) != 3 || (at.stride % 4 == 0 && at.offset % 4 == 0)) continue;
            if (odd_seen.size() < 40 && odd_seen.insert(vk.key ^ (u64)at.stride << 40 ^ (u64)at.offset << 52).second)
                LOG("[gl test] floats not aligned to 4: program %016llx, attribute %u, stride %u, offset %u\n", (unsigned long long)vk.key, a,
                    (unsigned)at.stride, (unsigned)at.offset);
        }
    }
    if (floats) {  // each kind of such draw once, for the log
        static std::unordered_set<u64> seen;
        const u64 kind = vk.key ^ (u64)d.topology << 1 ^ (u64)d.indexed << 3 ^ (u64)d.index_u16 << 4 ^ (u64)std::min<u32>(d.count, 4095) << 8;
        if (seen.size() < 150 && seen.insert(kind).second)
            LOG("[gl test] a draw with floats: program %016llx, topology %u, %s, %u vertices, first %u, %u attributes\n", (unsigned long long)vk.key,
                (unsigned)d.topology, !d.indexed ? "no indices" : d.index_u16 ? "16-bit indices" : "8-bit indices", d.count, d.first, d.num_attr);
    }
    for (u8 k : vp.loop_ints)  // (a loop that counts further than even the longer form is the CPU's)
        if ((s32)g.vs.i[k][0] >= (vk.key == own ? UNROLL : UNROLL_MORE)) {
            static u32 told;
            if (told++ < 4) LOG("[gl] vertex program entry %u: a loop of %d rounds, the CPU shades its draws\n", d.entry, (int)g.vs.i[k][0] + 1);
            hw_fallbacks++;
            return false;
        }
#endif
    // A vertex program not made yet: the CPU shades this draw meanwhile (the path gpu_vs = 0 takes), and it's made at the end of a frame
    // (compile_pending). One took Mesa 852 ms, a frame of 4.5 fps on entering an area (log, 2026-11-21).
    // (with a shader_wait method too, whatever uber says: none of them compiles for a draw)
    if ((switch_uber_mode() || wait_now()) && !vs_progs.count(vk.key)) {
        if (vs_pending_set.insert(vk.key).second) vs_pending.push_back({vk.key, vp.glsl});
        hw_fallbacks++;
        return false;
    }
    const FsPick pick = fs_pick(ds0);  // (shader_wait: its own shader, the uber one, a similar state's, or left out)
    const bool uber = pick.how == FS_UBER;
    const u64 fk = pick.fk;
    if (pick.how == FS_SKIP) {
        if (frame_log == 2) log_draw(ds0, "GPU-shaded", d.count, vk.key, "its fragment shader isn't made yet");
        return true;
    }
    const GLuint prog = pick_pipeline(pick, ds0, vk.key, &vp.glsl);
    if (!prog) {  // a stage failed: the CPU shades this one
        hw_fallbacks++;
        return false;
    }
    const u8 *ip = nullptr;
    if (d.indexed && !(ip = f60_rep ? f60_rep_bytes + f60_rep->i_off : pptr(d.index_addr))) {
        if (frame_log == 2) log_draw(ds0, "GPU-shaded", d.count, vk.key, "its indices aren't in memory");
        return true;
    }
    // What the CPU shaded before this goes first, as the game drew it. A flush frees the batch's draw states, this draw's among them
    // (raster_flush: batch.states.clear()), so the draw goes on with a copy. Calling it every time read freed memory: a viewport of
    // -131308032 and a depth scale of -481511936 in Mesa's error, a garbled screen, crashes (console, 2026-11-21).
    static DrawState held;
    const DrawState *dsp = d.ds;
    if (raster_batch_nonempty()) {
        held = *d.ds;
        dsp = &held;
        raster_flush();
    }
    const DrawState &ds = *dsp;
    const u64 t0 = now_ns();
    make_fixed_objects();
    use_counter++;

    // the vertices the draw reaches
    u32 minv, maxv;
    SentIndices *si = d.indexed && !f60_rep ? &sent_indices[sent_slot(d.index_addr, d.count)] : nullptr;
    if (si && si->serial == list_serial && si->addr == d.index_addr && si->count == d.count && si->u16s == (u32)d.index_u16) {
        minv = si->minv, maxv = si->maxv;
    } else if (d.indexed) {
        minv = 0xffff, maxv = 0;
        if (d.index_u16)
            for (u32 i = 0; i < d.count; i++) {
                u16 v;
                memcpy(&v, ip + 2 * i, 2);
                minv = std::min<u32>(minv, v), maxv = std::max<u32>(maxv, v);
            }
        else
            for (u32 i = 0; i < d.count; i++) minv = std::min<u32>(minv, ip[i]), maxv = std::max<u32>(maxv, ip[i]);
        if (si) *si = {list_serial, ~0u, d.index_addr, d.count, (u32)d.index_u16, minv, maxv, 0};
    } else {
        minv = d.first, maxv = d.first + d.count - 1;
    }
    if (!d.count || maxv < minv) return true;
    const u32 count = maxv - minv + 1;

    // which attribute each input register gets: the last one given it wins, as in load_inputs; past the draw's attributes, none
    s32 reg_attr[16];
    for (auto &r : reg_attr) r = -1;
    for (u32 a = 0; a <= d.in_maxi; a++) reg_attr[(d.in_map >> (4 * a)) & 0xf] = a < d.num_attr ? (s32)a : -1;
    VertexArray arrays[16];
    u32 n_arrays = 0, array_off[16];
    u8 reg_array[16] = {};
    for (u32 r = 0; r < 16; r++) {
        if (!(vp.inputs & (1u << r)) || reg_attr[r] < 0) continue;
        const Gx2Attr &at = d.attr[reg_attr[r]];
        if (!at.is_default && at.elems && at.stride) reg_array[r] = (u8)join_vertex_array(arrays, n_arrays, at);
    }
    hw_vdata.clear();
    // Straight into the ring, or not at all when a draw of this list sent the same; by way of hw_vdata when somebody reads it there (the
    // 60 fps option's record, the log of a frame, the tests).
    bool sent = ring.ptr && !f60_rep && !f60_want.load(std::memory_order_relaxed) && frame_log != 2 && !d.check_n;
#ifdef DKGL
    sent &= test < 0 && !dkgl_test && !vs_compare;
#endif
    for (u32 turn = 0; sent && turn < 2; turn++) {  // (again when the ring went on to its next segment halfway)
        const u32 epoch = ring_epoch;
        for (u32 k = 0; k < n_arrays && sent; k++) {
            const VertexArray &x = arrays[k];
            const u32 bytes = vertex_array_bytes(x, count), addr = d.base + x.lo + x.stride * minv;
            const u8 *src = pptr(addr);
            if (!src || !pptr(addr + bytes - 1)) return true;
            SentArray &e = sent_arrays[sent_slot(addr, bytes)];
            if (e.serial == list_serial && e.epoch == ring_epoch && e.addr == addr && e.stride == x.stride && e.bytes == bytes) {
                array_off[k] = e.off;
                hw_same_bytes += bytes;
                continue;
            }
            const u32 at = ring_alloc(bytes, 16);
            if (at == ~0u) {
                sent = false;
                break;
            }
            memcpy(ring.ptr + at, src, bytes);
            hw_sent_bytes += bytes;
            e = {list_serial, ring_epoch, addr, x.stride, bytes, at};
            array_off[k] = at;
        }
        if (epoch == ring_epoch) break;
    }
    for (u32 k = 0; k < n_arrays && !sent; k++) {
        const VertexArray &x = arrays[k];
        const u32 bytes = vertex_array_bytes(x, count);
        // (a kept frame drawn again: the bytes as they were, in the same order)
        const u8 *src = f60_rep ? f60_rep_bytes + f60_rep->v_off + hw_vdata.size() : pptr(d.base + x.lo + x.stride * minv);
        if (f60_rep ? hw_vdata.size() + bytes > f60_rep->v_len : !src || !pptr(d.base + x.lo + x.stride * minv + bytes - 1)) return true;
        array_off[k] = (u32)hw_vdata.size();
        hw_vdata.insert(hw_vdata.end(), src, src + bytes);
        hw_vdata.resize((hw_vdata.size() + 3) & ~(size_t)3);
    }
#ifdef DKGL
    // deko3d: an input the draw gives no array for gets an array too, its one value for each vertex. As a constant (dkgl.cpp: a
    // buffer of the one value, read with no stride) the draws that had them, game K's particles and effects, whose float arrays
    // leave most of the program's inputs to defaults, came out wrong at random; its models, with an array for every input, right.
    u32 const_off[16];
    bool const_array[16] = {};
    if (test == 2)
        for (u32 r = 0; r < 16; r++) {
            if (!(vp.inputs & (1u << r))) continue;
            const s32 a = reg_attr[r];
            const Gx2Attr *at = a >= 0 ? &d.attr[a] : nullptr;
            if (at && !at->is_default && at->elems && at->stride) continue;
            static const float k_zero[4] = {0, 0, 0, 0}, k_unit[4] = {0, 0, 0, 1};
            const float *v = !at ? k_zero : at->is_default ? g.default_attr[a].v : k_unit;
            const_off[r] = (u32)hw_vdata.size(), const_array[r] = true;
            hw_vdata.resize(hw_vdata.size() + (size_t)count * 16);
            for (u32 i = 0; i < count; i++) memcpy(hw_vdata.data() + const_off[r] + (size_t)i * 16, v, 16);
        }
#endif

#ifdef DKGL
    // (the test) One draw of each program that has floats: its first vertices as the CPU read them (load_vertex) beside the bytes
    // this draw gives the GPU for them, what the CPU's shader made of them, and the uniforms: to tell a wrong copy from a wrong shader.
    if (d.check_n && !vp.checked) {
        vp.checked = true;
        static u32 n_checks;
        if (n_checks++ < 60) {
            LOG("[dk check] program %016llx entry %u: %s, %u vertices %u..%u, first %u, topology %u, %u attributes, in_map %llx, ints %d %d %d\n",
                (unsigned long long)vk.key, d.entry, !d.indexed ? "no indices" : d.index_u16 ? "16-bit indices" : "8-bit indices", d.count, minv, maxv,
                d.first, (unsigned)d.topology, d.num_attr, (unsigned long long)d.in_map, (int)g.vs.i[0][0], (int)g.vs.i[0][1], (int)g.vs.i[0][2]);
            for (u32 k = 0; k < d.check_n; k++) {
                const u32 vi = d.check_idx[k];
                for (u32 r = 0; r < 16; r++) {
                    if (!(vp.inputs & (1u << r))) continue;
                    const s32 a = reg_attr[r];
                    const Gx2Attr *at = a >= 0 ? &d.attr[a] : nullptr;
                    if (!at || at->is_default || !at->elems || !at->stride) continue;
                    float gv[4] = {0, 0, 0, 1};
                    const VertexArray &x = arrays[reg_array[r]];
                    const size_t at_byte = (size_t)array_off[reg_array[r]] + (at->offset - x.lo) + (size_t)(vi - minv) * at->stride;
                    static const u32 k_size[4] = {1, 1, 2, 4};
                    const u32 fmt = at->fmt & 3;
                    bool inside = vi >= minv && vi <= maxv;
                    for (u32 e = 0; e < at->elems && e < 4 && inside; e++) {
                        const size_t b = at_byte + e * k_size[fmt];
                        if (b + k_size[fmt] > hw_vdata.size()) {
                            inside = false;
                            break;
                        }
                        if (fmt == 0) gv[e] = (float)(s8)hw_vdata[b];
                        else if (fmt == 1) gv[e] = (float)hw_vdata[b];
                        else if (fmt == 2) {
                            s16 v;
                            memcpy(&v, &hw_vdata[b], 2);
                            gv[e] = (float)v;
                        } else memcpy(&gv[e], &hw_vdata[b], 4);
                    }
                    const float *cv = d.check_in[k][a].v;
                    const bool same = inside && !memcmp(cv, gv, 16);
                    LOG("[dk check]   vertex %u v%u (attribute %d, format %u x%u, stride %u, offset %u): CPU %g %g %g %g, GPU's bytes %g %g %g %g%s\n", vi, r,
                        a, fmt, (unsigned)at->elems, at->stride, at->offset, cv[0], cv[1], cv[2], cv[3], gv[0], gv[1], gv[2], gv[3],
                        same ? "" : inside ? "  DIFFERENT" : "  OUTSIDE the copy");
                }
                const float *cp = (const float *)&d.check_out[k];
                LOG("[dk check]   vertex %u: the CPU's shader made pos %g %g %g %g col %g %g %g %g tc %g %g %g %g\n", vi, cp[0], cp[1], cp[2], cp[3], cp[8],
                    cp[9], cp[10], cp[11], cp[12], cp[13], cp[14], cp[15]);
            }
            u32 bools = 0;
            for (u32 i = 0; i < 16; i++) bools |= (u32)g.vs.b[i] << i;
            LOG("[dk check]   bools %04x\n", bools);
            for (u32 row = 0; row < 12; row++) {
                char u[8 * 32 + 1];
                for (u32 i = 0; i < 32; i++) {
                    u32 w;
                    memcpy(&w, (const u8 *)g.vs.f + (row * 32 + i) * 4, 4);
                    snprintf(u + i * 8, 9, "%08x", w);
                }
                LOG("[dk check]   f[%u..]: %s\n", row * 8, u);
            }
        }
    }
#endif
    // the target, as for a batch
    // (a kept frame drawn again: into the twins, which are always synced)
    Target *c = f60_rep ? f60_rep_c : get_target(ds.rt.color_addr, ds.rt.w, ds.rt.h, ds.rt.color_fmt & 7, false);
    const bool uses_depth = ds.depth_test || ds.depth_write || ds.stencil;  // (as metal_flush: a draw without them leaves the depth buffer be)
    Target *dt = f60_rep ? (uses_depth ? f60_rep_dt : nullptr)
                         : uses_depth && ds.rt.depth_addr && pptr(ds.rt.depth_addr) ? get_target(ds.rt.depth_addr, ds.rt.w, ds.rt.h, ds.rt.depth_fmt, true) : nullptr;
    ensure_synced(c);
    if (dt) ensure_synced(dt);
    const u64 f60_cv = c->version, f60_dv = dt ? dt->version : 0;  // (the 60 fps option's record: what this draw follows)
    {
        const u64 p0 = now_ns();
        prepare_depth_samples(ds);
        prep_depth_ns += now_ns() - p0;
    }
    draw_q = full_q();
    if (dyn_on && !f60_rep) draw_q = dyn_draw(c, dt, ds, ds.stencil || ds.depth_write || (ds.depth_test && ds.depth_func != 1));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo_for(c, dt));

    if (!hw_vao) {
        glGenVertexArrays(1, &hw_vao);
        glGenBuffers(1, &hw_vbo);
        glGenBuffers(1, &hw_ibo);
        glGenBuffers(1, &hw_ubo);
    }
    glBindVertexArray(hw_vao);
    Upload vb{ring.buf, 0};
    if (sent) glBindBuffer(GL_ARRAY_BUFFER, ring.buf);
    else {
        if (hw_vdata.empty()) hw_vdata.resize(4);
        vb = stream(GL_ARRAY_BUFFER, hw_vdata.data(), (u32)hw_vdata.size(), 16, hw_vbo);
        hw_sent_bytes += hw_vdata.size();
    }
    static const GLenum k_type[4] = {GL_BYTE, GL_UNSIGNED_BYTE, GL_SHORT, GL_FLOAT};
    u32 enabled = 0;
    for (u32 r = 0; r < 16; r++) {
        if (!(vp.inputs & (1u << r))) continue;
        const s32 a = reg_attr[r];
        const Gx2Attr *at = a >= 0 ? &d.attr[a] : nullptr;
#ifdef DKGL
        if (const_array[r]) {
            enabled |= 1u << r;
            glVertexAttribPointer(r, 4, GL_FLOAT, GL_FALSE, 16, (const void *)(uintptr_t)(vb.off + const_off[r]));
            continue;
        }
#endif
        if (!at || at->is_default || !at->elems || !at->stride) {
            static const float k_zero[4] = {0, 0, 0, 0}, k_unit[4] = {0, 0, 0, 1};
            glVertexAttrib4fv(r, !at ? k_zero : at->is_default ? g.default_attr[a].v : k_unit);
            continue;
        }
        const VertexArray &x = arrays[reg_array[r]];
        enabled |= 1u << r;
        glVertexAttribPointer(r, at->elems, k_type[at->fmt & 3], GL_FALSE, at->stride,
                              (const void *)(uintptr_t)(vb.off + array_off[reg_array[r]] + (at->offset - x.lo)));
    }
    for (u32 r = 0; r < 16; r++)  // only the changes: most draws read the same registers as the last
        if ((enabled ^ hw_enabled) >> r & 1) {
            if (enabled >> r & 1) glEnableVertexAttribArray(r);
            else glDisableVertexAttribArray(r);
        }
    hw_enabled = enabled;

    const u64 t1 = now_ns();
    // uniforms: the vertex block (f[96], depth, the integers with the bools in uInt[0].w), then the fragment block
    const u32 align = (u32)ubo_align;
    const u32 vs_size = (sizeof(VsHwUni) + align - 1) / align * align;
    hw_udata.resize(vs_size + sizeof(PsUni) + PS_EXTRA);
    auto *vu = (VsHwUni *)hw_udata.data();
    memcpy(vu->f, g.vs.f, sizeof vu->f);
    // (uLeft only for a program that reads it, sent only then: every other draw sends the block as before, no bigger, and as often the
    // same as the last draw's)
    const bool left = shader_left_reads(d.prog, d.entry) != 0;
    if (left) memcpy(vu->left, shader_left, sizeof vu->left);
    vu->draw[0] = ds.depth_scale, vu->draw[1] = ds.depth_offset, vu->draw[2] = 0, vu->draw[3] = widen_of(ds, d.count);
    for (u32 n = 0; n < 4; n++)
        for (u32 k = 0; k < 4; k++) vu->ints[n][k] = (s32)g.vs.i[n][k];
    u32 bools = 0;
    for (u32 i = 0; i < 16; i++) bools |= (u32)g.vs.b[i] << i;
    vu->ints[0][3] = (s32)bools;
    const u32 ps_size = fragment_uniforms(ds, hw_udata.data() + vs_size, uber);
    hw_ubo_bind(0, hw_udata.data(), left ? (u32)sizeof(VsHwUni) : (u32)offsetof(VsHwUni, left), hw_ubo);
    hw_ubo_bind(1, hw_udata.data() + vs_size, ps_size, hw_ubo);

    const u64 t2 = now_ns();
    bind_pipeline(prog);
    const u64 t2a = now_ns();
    set_state(ds, dt != nullptr);
    const u64 t2b = now_ns();
    if (frame_log == 2) {
        log_draw(ds, uber ? "GPU-shaded (uber shader)" : pick.how == FS_LIKE ? "GPU-shaded (a similar state's shader)" : "GPU-shaded", d.count, vk.key, nullptr);
        // its first two vertices as the GPU gets them, and the fixed values of the inputs no array feeds (texts drawn where nothing showed,
        // a mod's, 2026-12-08: the same textures and shaders as the game's own that showed)
        if (frame_log_n < 1500) {
            char b[900];
            int n = snprintf(b, sizeof b, "[frame]   vertices %u..%u from %08x,", minv, maxv, d.base);
            if (d.indexed) {
                n += snprintf(b + n, sizeof b - n, " indices at %08x:", d.index_addr);
                for (u32 i = 0; i < d.count && i < 12; i++) {
                    u32 v = ip[i];
                    if (d.index_u16) {
                        u16 h;
                        memcpy(&h, ip + 2 * i, 2);
                        v = h;
                    }
                    n += snprintf(b + n, sizeof b - n, " %u", v);
                }
                n += snprintf(b + n, sizeof b - n, ";");
            }
            n += snprintf(b + n, sizeof b - n, " inputs:");
            for (u32 r = 0; r < 16 && n < (int)sizeof b - 120; r++) {
                if (!(vp.inputs & (1u << r))) continue;
                const s32 a = reg_attr[r];
                const Gx2Attr *at = a >= 0 ? &d.attr[a] : nullptr;
                float v[2][4] = {{0, 0, 0, 0}, {0, 0, 0, 0}};
                const char *kind = "array";
                if (!at) kind = "none";
                else if (at->is_default) {
                    kind = "fixed";
                    memcpy(v[0], g.default_attr[a].v, 16);
                    memcpy(v[1], g.default_attr[a].v, 16);
                } else if (!at->elems || !at->stride) kind = "empty";
                else {
                    static const u32 k_size[4] = {1, 1, 2, 4};
                    const u32 fmt = at->fmt & 3;
                    const VertexArray &x = arrays[reg_array[r]];
                    for (u32 k = 0; k < 2; k++) {
                        const size_t at_byte = (size_t)array_off[reg_array[r]] + (at->offset - x.lo) + (size_t)k * at->stride;
                        for (u32 e = 0; e < at->elems && e < 4; e++) {
                            const size_t o = at_byte + e * k_size[fmt];
                            if (o + k_size[fmt] > hw_vdata.size()) break;
                            if (fmt == 0) v[k][e] = (float)(s8)hw_vdata[o];
                            else if (fmt == 1) v[k][e] = (float)hw_vdata[o];
                            else if (fmt == 2) {
                                s16 s;
                                memcpy(&s, &hw_vdata[o], 2);
                                v[k][e] = (float)s;
                            } else memcpy(&v[k][e], &hw_vdata[o], 4);
                        }
                    }
                }
                n += snprintf(b + n, sizeof b - n, " v%u %s (%g %g %g %g | %g %g %g %g);", r, kind, v[0][0], v[0][1], v[0][2], v[0][3], v[1][0], v[1][1],
                              v[1][2], v[1][3]);
            }
            LOG("%s\n", b);
            // the vertex shader's float uniforms that changed since the last draw logged (all of them for the first)
            static float last_f[96][4];
            static u32 last_n = ~0u;
            const bool all = last_n == ~0u || frame_log_n < last_n;
            last_n = frame_log_n;
            n = snprintf(b, sizeof b, "[frame]   uniforms:");
            bool any = false;
            for (u32 i = 0; i < 96; i++) {
                const float *f = (const float *)&g.vs.f[i];
                if (!all && !memcmp(f, last_f[i], 16)) continue;
                memcpy(last_f[i], f, 16);
                any = true;
                if (n > (int)sizeof b - 80) {
                    LOG("%s\n", b);
                    n = snprintf(b, sizeof b, "[frame]   uniforms:");
                }
                n += snprintf(b + n, sizeof b - n, " c%u %g %g %g %g;", i, f[0], f[1], f[2], f[3]);
            }
            if (any) LOG("%s\n", b);
        }
    }
    bind_textures(ds);
    const u64 t3 = now_ns();
    draw_sub_ns[0] += t2a - t2, draw_sub_ns[1] += t2b - t2a, draw_sub_ns[2] += t3 - t2b;
    // One frame's draws in the log, every minute from the 50th second, four times: what each is drawn with, to find a draw that
    // doesn't show (game K's lower screen's background and letters of its texts, with deko3d).
    {
        static u64 last_dump;
        static u32 dumps, line, left;
        if (!left && dumps < 0 && g_frame % 3600 >= 3000 && g_frame % 3600 < 3020 && g_frame > last_dump + 600)
            last_dump = g_frame, dumps++, line = 0, left = 700;  // (700 draws: a frame or two, whatever the frame counter does meanwhile)
        if (left) {
            left--;
            const TexUnitState &t0 = ds.tex[0];
            {  // the vertex arrays: each input register's format, elements and stride (c: a constant), then the first vertices' bytes
                char at[256] = "", hex[200] = "";
                int n = 0;
                static const char k_fmt[4] = {'b', 'B', 's', 'f'};
                for (u32 r = 0; r < 16 && n < 230; r++) {
                    if (!(vp.inputs & (1u << r))) continue;
                    const s32 a = reg_attr[r];
                    const Gx2Attr *x = a >= 0 ? &d.attr[a] : nullptr;
                    if (!x || x->is_default || !x->elems || !x->stride) n += snprintf(at + n, sizeof at - n, " v%u:c", r);
                    else n += snprintf(at + n, sizeof at - n, " v%u:%c%u/%u+%u", r, k_fmt[x->fmt & 3], (unsigned)x->elems, x->stride, x->offset);
                }
                for (size_t i = 0, m = 0; i < hw_vdata.size() && i < 64; i++) m += snprintf(hex + m, sizeof hex - m, "%02x", hw_vdata[i]);
                LOG("[draw %u] inputs%s; first %u, vertices %u..%u, %u arrays, %zu bytes: %s; ints %d %d %d\n", line, at, d.first, minv, maxv, n_arrays,
                    hw_vdata.size(), hex, (int)g.vs.i[0][0], (int)g.vs.i[0][1], (int)g.vs.i[0][2]);
            }
            LOG("[draw %u] vp %g %g %gx%g rt %ux%u, %u %s%s, vs %016llx fs %016llx%s, depth %d/%u/%d scale %g offset %g, stencil %d (%u ref %u mask %x/%x ops "
                "%u %u %u), alpha test %d (%u ref %u), blend %d (%u %u %u, %u %u %u) logic %u mask %08x, cull %u, scissor %u, clip %d, tev %u, lit %d, "
                "tex0 %d%s type %u %ux%u levels %u fmt %u wrap %u %u\n",
                line++, (double)ds.vp_x, (double)ds.vp_y, (double)(2 * ds.vp_hw), (double)(2 * ds.vp_hh), ds.rt.w, ds.rt.h, d.count,
                d.indexed ? (d.index_u16 ? "u16" : "u8") : "arrays", d.topology == 1 ? " strip" : d.topology == 2 ? " fan" : "",
                (unsigned long long)vk.key, (unsigned long long)fk, uber ? " (uber)" : "", (int)ds.depth_test, (unsigned)ds.depth_func, (int)ds.depth_write,
                (double)ds.depth_scale, (double)ds.depth_offset, (int)ds.stencil, (unsigned)ds.st_func, (unsigned)ds.st_ref, (unsigned)ds.st_mask_in,
                (unsigned)ds.st_mask_w, (unsigned)ds.st_fail, (unsigned)ds.st_zfail, (unsigned)ds.st_zpass, (int)ds.alpha_test, (unsigned)ds.alpha_func,
                (unsigned)ds.alpha_ref, (int)ds.blend, (unsigned)ds.eq_rgb, (unsigned)ds.sf_rgb, (unsigned)ds.df_rgb, (unsigned)ds.eq_a, (unsigned)ds.sf_a,
                (unsigned)ds.df_a, (unsigned)ds.logic_op, (unsigned)ds.color_mask, (unsigned)ds.cull, (unsigned)ds.scissor_mode, (int)ds.clip_enable,
                (unsigned)ds.tev_count, (int)ds.lighting, (int)ds.need_tex[0], t0.null_tex ? " null" : "", (unsigned)t0.type, t0.w, t0.h, t0.levels, t0.fmt,
                (unsigned)t0.wrap_s, (unsigned)t0.wrap_t);
        }
    }
#ifdef DKGL
    // (dkgl.cpp: depth first) a draw of which only the nearest pixels can show, and whose shader does no more than its alpha test to them
    if (dkgl_depth_first() && dt && pick.how != FS_LIKE && ds.depth_test && ds.depth_write && ds.color_write && ds.need_shade && !ds.stencil &&
        !ds.wbuffer && ds.scissor_mode != 1) {
        if (!ds.alpha_test) dkgl_next_draw(1, 0);
        else if (const GLuint p = uber ? 0 : depth_program(ds, fk)) dkgl_next_draw(2, p);
    }
#endif
    const GLenum mode = d.topology == 1 ? GL_TRIANGLE_STRIP : d.topology == 2 ? GL_TRIANGLE_FAN : GL_TRIANGLES;
    const GLenum index_type = d.index_u16 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
#ifdef DKGL
    if (false && floats && mode != GL_TRIANGLES && d.count >= 3) {  // (a test) the strip or fan as the list of its triangles
        static std::vector<u16> tri;
        tri.clear();
        auto vtx = [&](u32 i) -> u16 {
            if (!d.indexed) return (u16)i;
            u16 v = ip[i];
            if (d.index_u16) memcpy(&v, ip + 2 * i, 2);
            return (u16)(v - minv);
        };
        for (u32 i = 2; i < d.count; i++) {
            if (mode == GL_TRIANGLE_FAN) tri.push_back(vtx(0)), tri.push_back(vtx(i - 1)), tri.push_back(vtx(i));
            else if (i & 1) tri.push_back(vtx(i - 1)), tri.push_back(vtx(i - 2)), tri.push_back(vtx(i));
            else tri.push_back(vtx(i - 2)), tri.push_back(vtx(i - 1)), tri.push_back(vtx(i));
        }
        const Upload ib = stream(GL_ELEMENT_ARRAY_BUFFER, tri.data(), (u32)tri.size() * 2, 4, hw_ibo);
        glDrawElementsBaseVertex(GL_TRIANGLES, (GLsizei)tri.size(), GL_UNSIGNED_SHORT, (const void *)(uintptr_t)ib.off, 0);
    } else if (test == 3 && !(d.indexed && d.index_u16) && d.count <= 65536) {
        // (a test) 16-bit indices for every draw: the draws that came out wrong with the GPU's vertex shaders under deko3d were the
        // ones with 8-bit indices (game K's particles and effects) and the ones with none (its 2D); its models, with 16-bit ones, right.
        static std::vector<u16> wide;
        wide.resize(d.count);
        for (u32 i = 0; i < d.count; i++) wide[i] = d.indexed ? (u16)(ip[i] - minv) : (u16)i;
        const Upload ib = stream(GL_ELEMENT_ARRAY_BUFFER, wide.data(), d.count * 2, 4, hw_ibo);
        glDrawElementsBaseVertex(mode, d.count, GL_UNSIGNED_SHORT, (const void *)(uintptr_t)ib.off, 0);
    } else if (si && si->epoch == ring_epoch) {  // these indices are in the ring already (below), counted from 0
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ring.buf);
        glDrawElementsBaseVertex(mode, d.count, index_type, (const void *)(uintptr_t)si->off, 0);
    } else if (d.indexed && minv) {
        // The indices counted from 0 here, and no base vertex: dkgl.cpp makes a base vertex the arrays' start moved back by base
        // times the stride, and with a stride not a multiple of 4 that start isn't aligned for the GPU's reads. game K's 2D and
        // particles (floats beside bytes) lost letters and came out as squares at random, at 60 fps (console, 2026-12-03).
        static std::vector<u8> rebased;
        const u32 isz = d.index_u16 ? 2 : 1;
        rebased.resize((size_t)d.count * isz);
        if (d.index_u16)
            for (u32 i = 0; i < d.count; i++) {
                u16 v;
                memcpy(&v, ip + 2 * i, 2);
                v = (u16)(v - minv);
                memcpy(rebased.data() + 2 * i, &v, 2);
            }
        else
            for (u32 i = 0; i < d.count; i++) rebased[i] = (u8)(ip[i] - minv);
        const Upload ib = stream(GL_ELEMENT_ARRAY_BUFFER, rebased.data(), d.count * isz, 4, hw_ibo);
        if (si && ib.buf == ring.buf) si->epoch = ring_epoch, si->off = ib.off;
        glDrawElementsBaseVertex(mode, d.count, index_type, (const void *)(uintptr_t)ib.off, 0);
    } else
#endif
    if (d.indexed) {
        const Upload ib = stream(GL_ELEMENT_ARRAY_BUFFER, ip, d.count * (d.index_u16 ? 2 : 1), 4, hw_ibo);
        // the copies start at vertex minv: the indices count from 0
#ifdef DKGL
        if (si && ib.buf == ring.buf) si->epoch = ring_epoch, si->off = ib.off;  // (minv is 0 here)
#endif
        glDrawElementsBaseVertex(mode, d.count, index_type, (const void *)(uintptr_t)ib.off, -(GLint)minv);
    } else {
        glDrawArrays(mode, 0, d.count);
    }
#ifdef DKGL
    if (false) dkgl_wait();
    if (d.check_n && dkgl_test) dk_check_outputs(d, vp, vk.key, minv, maxv);
    else if (d.check_n && vs_compare) dk_compare_outputs(d, vp, vk.key, minv, maxv, ds.depth_scale, ds.depth_offset);
#endif
    const u64 t4 = now_ns();
    draw_part_ns[0] += t1 - t0, draw_part_ns[1] += t2 - t1, draw_part_ns[2] += t3 - t2, draw_part_ns[3] += t4 - t3;
    if (d.check_n && !vp.checked && vp.sh) check_vertices(d, ds, vp, vk.key, minv);
    glBindVertexArray(vao);  // metal_flush's, as it expects

    if (ds.color_write && ds.color_mask && !f60_rep) {
        // render to texture: decoded again, after a write-back, when it's sampled. Once for each time the target goes ahead of memory,
        // not once a draw: texcache_invalidate walks every texture the runtime holds, 1000+ of them after 15 minutes of game Z3, and each
        // draw cost twice what it did at first (0.11 to 0.24 ms; log and audit, 2026-11-22). A write-back, which is what lets the
        // texture be decoded, clears gpu_newer, so the next draw invalidates again.
        const bool was_ahead = c->gpu_newer;
        mark_drawn(c);
        if (!was_ahead) texcache_invalidate(c->addr, c->bytes);
    }
    if (dt && (ds.depth_write || (ds.stencil && ds.st_mask_w)) && !f60_rep) mark_drawn(dt);
    if (dt && ds.stencil && ds.st_mask_w) dt->st_zero = false;
    if (f60_want.load(std::memory_order_relaxed) && !f60_rep) f60_record_draw(d, ds, ip, c, f60_cv, dt, f60_dv);
    hw_draws++;
    hw_verts += count;
    st_draws++;
    check_gl("a draw with a vertex program");
    flush_ns += now_ns() - t0;
    return true;
}

void materialize_displays(u32 paddr, u32 size);   // below
void drop_displays_public(u32 paddr, u32 size);

// The menu's "Reset GPU caches": every texture, sampler, table and shader made again from the game's state, as at a fresh start, to tell
// a stale cache from a wrong translation when something looks wrong (game Z3's striped sky after the a cave, 2026-11-21).
// Asked from the menu's thread, done on this one at the next present.
std::atomic<bool> reset_wanted{false};
// (any thread) how many of the last sessions' shaders are made, of how many: for the frontend's notice
int gl_test_mode() {
#ifdef DKGL
    return dkgl_test ? 1 + (int)(g_frame / 600 % 5) : -1;
#else
    return -1;
#endif
}
void gl_preload_progress(u32 *done, u32 *total) { *done = preload_done, *total = preload_total; }
// the shaders made while the game runs, for the frontend's bar: how many wait (deko3d's compile thread; OpenGL compiles each on the spot,
// so none wait there) and how many have been made so far
#ifdef DKGL
extern "C" void dkgl_compile_status(unsigned *waiting, unsigned *made);
#endif
void gl_runtime_shaders(u32 *waiting, u32 *made) {
#ifdef DKGL
    unsigned w = 0, m = 0;
    dkgl_compile_status(&w, &m);
    *waiting = w, *made = m;
#else
    *waiting = 0, *made = stages_made;
#endif
}
// The in-game menu's "Depth like the 3DS" (kept per game; off unless chosen, a test): depth past the near and far planes clamped per
// pixel instead of the triangle clipped there (GL_DEPTH_CLAMP; deko3d's rasterizer depth clamp, ViewVolumeClipControl 0x101A, Mesa's
// own value for it). A game's depth offset (polygon offset) can push a ground past the near plane: the PICA draws it at the plane's
// depth, GL cut it away and showed the backdrop under it (console, 2026-12-06: a blue sky through the grass). Tried on 2026-12-05 only
// together with clip distances, which broke every game; by itself, untested when written.
std::atomic<int> clamp_wanted{-1};
void gl_depth_clamp(bool on) { clamp_wanted = on; }

void gl_reset_caches() { reset_wanted = true; }
void gl_log_frame() { frame_log = 1; }  // (the menu: the next frame's draws into the log, log_draw)
void gl_precise_position(int how) { dk_precise = how; }  // (frontend_switch.cpp: the game's render.txt, before the first shader)
void reset_caches() {
    for (auto &kv : textures) glDeleteTextures(1, &kv.second.id);
    textures.clear();
    for (auto &kv : samplers) glDeleteSamplers(1, &kv.second);
    samplers.clear();
    light_cache.held.reset();
    fog_cache.held.reset();
    pt_cache.held.reset();
    for (auto &kv : pipes)
        if (kv.second) glDeleteProgramPipelines(1, &kv.second);
    pipes.clear();
    for (auto *m : {&vs_progs, &fs_progs}) {
        for (auto &kv : *m)
            if (kv.second) glDeleteProgram(kv.second);
        m->clear();
    }
    vps.clear();
    fs_sources.clear(), fs_state_keys.clear(), fs_live_keys.clear(), fs_state_last = fs_draw_last = 0;
#ifdef DKGL
    depth_programs.clear(), dk_wait_hash[0].clear(), dk_wait_hash[1].clear();
#endif
    vs_pending.clear();
    vs_pending_set.clear();
    fs_pending.clear();
    fs_pending_set.clear();
    like_exact.clear(), like_loose.clear(), like_last = 0;  // (shader_wait's similar states: their shaders are gone)
    texcache_invalidate(0, 0xffffffffu);
    state_valid = pipe_valid = false;
    LOG("[gl] caches reset from the menu: textures, samplers, tables and shaders are made again\n");
}

void metal_guest_read(u32 paddr, u32 size) {
    if (!active || !gl_ready) return;
    if (frame_log == 2 && size != 0xffffffffu) LOG("[frame] memory %08x+%x read (a texture, a copy or a transfer through memory)\n", paddr, size);
    if (size <= 0x400 && peek_target(paddr, size)) {
        wb_peeks++;
        static bool told;
        if (!told) {
            told = true;
            LOG("[gl] CPU read of %08x+%x: only its 8x8 tiles read from the GPU (peek_target)\n", paddr, size);
        }
    } else if (const u32 n = write_back_overlapping(paddr, size)) {
        wb_reads += n;
        // which reads these are, the first few of each (the texture units' are logged with what they asked for: gl_target_as_texture)
        static std::vector<u64> seen;
        const u64 key = (u64)paddr << 32 | size;
        if (seen.size() < 24 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
            seen.push_back(key);
            for (auto &t : targets)
                if (overlaps(t->addr, t->bytes, paddr, size))
                    LOG("[gl] CPU read of %08x+%x: write-back of %s target %08x %ux%u format %u\n", paddr, size, t->depth ? "depth" : "colour",
                        t->addr, t->w, t->h, t->fmt);
        }
    }
    materialize_displays(paddr, size);  // an LCD buffer read as a texture, say: the deferred transfer, in memory now
}

void metal_guest_prewrite(u32 paddr, u32 size) {
    if (!active || !gl_ready) return;
    drop_displays_public(paddr, size);  // about to be overwritten
    for (auto &t : targets)  // all of it replaced: nothing to keep
        if (t->gpu_newer && t->addr >= paddr && t->addr + t->bytes <= paddr + size) t->gpu_newer = false;
    wb_prewrites += write_back_overlapping(paddr, size);  // the rest, in memory before the CPU writes part of it
}

void metal_writeback_all() { metal_guest_read(0, 0xffffffffu); }

// The end of a command list, before the game hears of it. A game may have the GPU draw a small picture into its own memory and then copy it
// with the CPU, and nothing says so: no cache operation is needed there, as the CPU never had those bytes. The library that makes Mii
// faces does it in a game of 2011 (128x128 and two smaller levels, one after the other in a buffer, then copied together): the faces
// came out as whatever was in that memory, no eyes and a pink haze round the head (2026-12-20). So what a list leaves in a small target
// outside VRAM goes to memory at its end. One drawn over and over is an effect of every frame's, and the read of it a wait for the GPU:
// not after 150 lists with no pause of a second.
u32 wb_lists;  // for the log
void metal_list_end() {
    if (!active || !gl_ready) return;
    static std::vector<std::pair<u32, u32>> now;
    now.clear();
    for (auto &t : targets) {
        if (t->in_list != list_serial || !t->gpu_newer || t->depth || t->addr < 0x20000000u || t->bytes > 0x10000) continue;
        if (g_frame > t->list_frame + 60) t->lists = 0;
        t->list_frame = g_frame;
        if (t->lists >= 150) continue;
        t->lists++;
        now.push_back({t->addr, t->bytes});
    }
    for (const auto &r : now) wb_lists += write_back_overlapping(r.first, r.second);
}

// A texture copy (GX TextureCopy) of a whole colour target, as on the Wii U (gx2_texture_copy): done by the GPU into a target at the
// copy's destination, guest memory left as it was there (the destination is then newer than memory, written back if the CPU reads it). In
// one piece the destination has the source's size; with gaps between rows, each of the source's tile rows starts one of the destination's,
// as wide as a row and its gap, the copied rows its first in memory (its top ones). game Z3 copied a target through guest memory this way
// in places, with a write-back and an upload each time: 7.5 fps (console log, 2026-11-21). Anything else is the CPU's (false).
// A copy of part of a colour target: whole rows of tiles of it, all its width or its first tiles of each row (the source's gap the rest
// of the row), into a destination in one piece. That is how a game takes what it drew in a corner of its frame as a texture: one draws
// 256x256, 128x128 and 16x32 pictures at the bottom left of its 256x416 frame in battles and copies each out, three a frame, and each
// was the whole frame read from the GPU, copied in memory, decoded and uploaded: the GPU thread 62% busy with the battle at 30 fps and
// the map at 60 (console log, 2026-12-05). The destination is a target of the copied size, all of it replaced, sampled where it lies
// (target_at) when the texture asked for has its size.
u32 part_copies;
bool gl_texture_copy_part(u32 in_paddr, u32 out_paddr, u32 size, u32 in_width_gap, u32 out_width_gap) {
    if (!effects_on || out_width_gap >> 16) return false;
    const u32 in_w = (in_width_gap & 0xffff) * 16, in_gap = (in_width_gap >> 16) * 16;
    for (auto &t : targets) {
        Target *src = t.get();
        if (src->depth || !src->synced || in_paddr < src->addr || in_paddr >= src->addr + src->bytes) continue;
        const u32 bpp = color_bpp(src->fmt), tile_row = src->w * 8 * bpp, off = in_paddr - src->addr;
        if (off % tile_row) continue;
        u32 w, rows;
        if (!in_gap) {
            if (size % tile_row) continue;
            w = src->w, rows = size / tile_row * 8;
        } else {
            if (in_w + in_gap != tile_row || in_w % (64 * bpp) || size % in_w) continue;
            w = in_w / (8 * bpp), rows = size / in_w * 8;
        }
        const u32 row0 = off / tile_row * 8;  // (memory's rows, from the top)
        if (!rows || row0 + rows > src->h || w > 1024 || rows > 1024) continue;
        if (overlaps(src->addr, src->bytes, out_paddr, w * rows * bpp)) continue;  // (get_target would drop the source)
        Target *dst = get_target(out_paddr, w, rows, src->fmt, false);
        if (dst == src) return false;
        whole(*src), replaced(*dst);
        static GLuint rf, df;
        if (!rf) glGenFramebuffers(1, &rf), glGenFramebuffers(1, &df);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, rf);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->tex, 0);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, df);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst->tex, 0);
        glDrawBuffer(GL_COLOR_ATTACHMENT0);
        glDisable(GL_SCISSOR_TEST);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        const GLint S = (GLint)res_scale, y0 = (GLint)(src->h - row0 - rows);  // (GL's rows go up)
        glBlitFramebuffer(0, y0 * S, (GLint)w * S, (y0 + (GLint)rows) * S, 0, 0, (GLint)w * S, (GLint)rows * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glDrawBuffer(GL_BACK);
        dst->synced = true;  // all of it the copy's: nothing of memory's to bring first
        mark_drawn(dst);
        gpu_copies++;
        if (part_copies++ < 6)
            LOG("[gl] texture copy %08x -> %08x, %x bytes: rows %u to %u, %u wide, of colour target %08x %ux%u, on the GPU\n", in_paddr, out_paddr, size,
                row0, row0 + rows, w, src->addr, src->w, src->h);
        check_gl("a texture copy of part of a target");
        return true;
    }
    return false;
}

// A copy between two places of the same colour target: a rectangle of its 8x8 tiles onto another. A game's glow repeats its picture's last
// column and rows of tiles past its edge this way before it is blurred, three copies a frame: each read the target from the GPU, which
// had just been given the whole scene to draw, so nothing of the next frame could start before this one was done (console log,
// 2026-12-16). In one piece, or rows as long as the target's with the copied tiles at one place of each.
u32 tile_copies;
bool gl_texture_copy_tiles(u32 in_paddr, u32 out_paddr, u32 size, u32 in_width_gap, u32 out_width_gap) {
    if (!effects_on || !size) return false;
    const u32 in_gap = (in_width_gap >> 16) * 16, out_gap = (out_width_gap >> 16) * 16;
    const u32 run = in_gap ? (in_width_gap & 0xffff) * 16 : size;
    if (!run || size % run || (in_gap != 0) != (out_gap != 0) || (out_gap && ((out_width_gap & 0xffff) * 16 != run || out_gap != in_gap))) return false;
    const u32 runs = size / run, total = (runs - 1) * (run + in_gap) + run;
    bool drawn = false;
    for (auto &t : targets) drawn |= t->gpu_newer && (overlaps(t->addr, t->bytes, in_paddr, total) || overlaps(t->addr, t->bytes, out_paddr, total));
    if (!drawn) return false;  // (memory only: the CPU's)
    struct Rect {
        u32 x, y, w, h;  // in tiles, from memory's first
    } in{}, out{};
    auto fits = [&](const Target &t, u32 addr, Rect &r) {
        const u32 tile = 64 * color_bpp(t.fmt), per_row = t.w / 8;
        if (addr < t.addr || (u64)addr + total > (u64)t.addr + t.bytes || (addr - t.addr) % tile || run % tile) return false;
        const u32 first = (addr - t.addr) / tile, n = run / tile;
        r.x = first % per_row, r.y = first / per_row;
        if (in_gap) {
            if (run + in_gap != per_row * tile || r.x + n > per_row) return false;
            r.w = n, r.h = runs;
        } else if (r.x + n <= per_row) {
            r.w = n, r.h = 1;
        } else {
            if (r.x || n % per_row) return false;
            r.w = per_row, r.h = n / per_row;
        }
        return true;
    };
    Target *t = nullptr;
    for (auto &o : targets) {
        if (o->depth || ((o->w | o->h) & 7) || (t && (t->synced || !o->synced)) || !fits(*o, in_paddr, in) || !fits(*o, out_paddr, out)) continue;
        if (in.w == out.w && in.h == out.h && syncs_on_gpu(o.get())) t = o.get();
    }
    if (!t || !fits(*t, in_paddr, in) || !fits(*t, out_paddr, out)) return false;
    if (in.x < out.x + out.w && out.x < in.x + in.w && in.y < out.y + out.h && out.y < in.y + in.h) return false;  // (onto itself: in its order)
    ensure_synced(t);
    whole(*t);
    static GLuint rf, df;
    if (!rf) glGenFramebuffers(1, &rf), glGenFramebuffers(1, &df);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rf);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, df);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->tex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const GLint P = 8 * (GLint)res_scale, H = (GLint)t->h / 8;  // (memory's rows go down, GL's up)
    auto gl_y = [&](const Rect &r) { return (H - (GLint)(r.y + r.h)) * P; };
    const GLint w = (GLint)in.w * P, h = (GLint)in.h * P, sx = (GLint)in.x * P, sy = gl_y(in), dx = (GLint)out.x * P, dy = gl_y(out);
    glBlitFramebuffer(sx, sy, sx + w, sy + h, dx, dy, dx + w, dy + h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDrawBuffer(GL_BACK);
    mark_drawn(t);
    drop_displays_public(out_paddr, total);
    texcache_invalidate(t->addr, t->bytes);
    gpu_copies++;
    if (tile_copies++ < 6)
        LOG("[gl] texture copy %08x -> %08x, %x bytes: %ux%u tiles of colour target %08x %ux%u onto others of its own, on the GPU\n", in_paddr, out_paddr,
            size, in.w, in.h, t->addr, t->w, t->h);
    check_gl("a texture copy inside a target");
    return true;
}

bool gl_texture_copy(u32 in_paddr, u32 out_paddr, u32 size, u32 in_width_gap, u32 out_width_gap) {
    state_valid = pipe_valid = false;
    if (!active || !gl_ready) return false;
    if (frame_log == 2) LOG("[frame] a texture copy %08x -> %08x, %x bytes (rows %x, %x)\n", in_paddr, out_paddr, size, in_width_gap, out_width_gap);
    Target *src = nullptr;
    for (auto &t : targets)
        if (!t->depth && t->synced && t->addr == in_paddr && t->bytes == (size & ~15u)) src = t.get();
    if (!src && gl_texture_copy_part(in_paddr, out_paddr, size & ~15u, in_width_gap, out_width_gap)) return true;
    if (!src && gl_texture_copy_tiles(in_paddr, out_paddr, size & ~15u, in_width_gap, out_width_gap)) return true;
    if (!src) {  // which copies the CPU is left, the first few of each kind, with the targets over the source (game Z3's day change, 2026-11-22)
        static std::vector<u64> seen;
        const u64 key = (u64)in_paddr << 32 | size;
        if (seen.size() < 12 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
            seen.push_back(key);
            LOG("[gl] texture copy %08x -> %08x, %x bytes (rows %x, %x) left to the CPU: no synced colour target is its source\n", in_paddr,
                out_paddr, size, in_width_gap, out_width_gap);
            for (auto &t : targets)
                if (overlaps(t->addr, t->bytes, in_paddr, size))
                    LOG("[gl]   over it: %s target %08x %ux%u format %u, %s, %s\n", t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt,
                        t->synced ? "synced" : "not synced", t->gpu_newer ? "ahead of memory" : "as memory");
        }
        return false;
    }
    const u32 bpp = color_bpp(src->fmt), tile_row = src->w * 8 * bpp;
    const u32 in_w = (in_width_gap & 0xffff) * 16, in_gap = (in_width_gap >> 16) * 16;
    const u32 out_w = (out_width_gap & 0xffff) * 16, out_gap = (out_width_gap >> 16) * 16;
    u32 w, h = src->h;
    if (!in_gap && !out_gap) {
        w = src->w;
    } else {
        if ((in_gap && in_w != tile_row) || out_w != tile_row || !out_gap || (out_w + out_gap) % (8 * bpp)) return false;
        w = (out_w + out_gap) / (8 * bpp);
        while (h & (h - 1)) h += h & -h;  // a texture's height: the next power of two
    }
    if (w > 1024 || h > 1024 || overlaps(src->addr, src->bytes, out_paddr, w * h * bpp)) return false;  // (get_target would drop the source)
    Target *dst = get_target(out_paddr, w, h, src->fmt, false);
    if (dst == src) return false;
    ensure_synced(dst);  // what the copy leaves alone, from memory
    whole(*src), whole(*dst);
    // the source's rows top to bottom into the destination's top rows: GL rows h - src->h .. h of it, at the internal resolution
    static GLuint rf, df;
    if (!rf) glGenFramebuffers(1, &rf), glGenFramebuffers(1, &df);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, rf);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->tex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, df);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst->tex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const GLint S = (GLint)res_scale;
    glBlitFramebuffer(0, 0, src->w * S, src->h * S, 0, (h - src->h) * S, src->w * S, h * S, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDrawBuffer(GL_BACK);
    mark_drawn(dst);
    gpu_copies++;
    check_gl("a texture copy");
    return true;
}

// A memory fill that covers a render target whole is a clear on the GPU, and guest memory is left as it was: the target is then newer
// than memory, and anything that reads that memory asks for it (metal_guest_read) as for anything drawn. Games clear their colour and depth
// targets this way every frame; done by the CPU, each was a fill of guest memory and then a whole upload of the target (log, 2026-11-21:
// the GPU thread 80-93% busy). A fill whose pixels aren't all the same in the target's format, or that covers a target only in part, is
// left to the CPU (false).
void clear_target(Target &tg, const u8 *pat);
void clear_target_rows(Target &tg, const u8 *pat, u32 row0, u32 row1, u32 col0 = 0, u32 col1 = 0);
u32 bands_cleared;  // for the log
// A fill of some of a target's tiles and nothing else: cleared in the target, as a draw into it would be. The targets over it are in memory
// first otherwise, the GPU drained (a game clears what is left of its glow's picture past the halved one, twice a frame, 2026-12-16).
// False: no target holds all of the fill, or it can't be brought up to date on the GPU, or what it covers isn't newer than memory.
u32 part_fills;
bool fill_part(u32 start, u32 len, const u8 *pat) {
    if (!effects_on) return false;
    bool drawn = false;
    for (auto &t : targets) drawn |= t->gpu_newer && overlaps(t->addr, t->bytes, start, len);
    if (!drawn) return false;
    Target *t = nullptr;
    for (auto &o : targets) {
        const u32 bpp = o->depth ? depth_bpp(o->fmt) : color_bpp(o->fmt), tile = 64 * bpp;
        if (start < o->addr || (u64)start + len > (u64)o->addr + o->bytes || ((o->w | o->h) & 7) || (start - o->addr) % tile || len % tile) continue;
        bool even = true;
        for (u32 i = bpp; i < 12; i++) even &= pat[i] == pat[i % bpp];
        if (even && (!t || (!t->synced && o->synced)) && syncs_on_gpu(o.get())) t = o.get();
    }
    if (!t) return false;
    for (auto &o : targets)  // (a target of the other kind there: left as it was)
        if (o->depth != t->depth && (o->gpu_newer || o->synced) && overlaps(o->addr, o->bytes, start, len)) return false;
    ensure_synced(t);
    const u32 tile = 64 * (t->depth ? depth_bpp(t->fmt) : color_bpp(t->fmt)), per_row = t->w / 8;
    for (u32 i = (start - t->addr) / tile, end = i + len / tile; i < end;) {
        const u32 x = i % per_row, y = i / per_row, n = x ? std::min(per_row - x, end - i) : end - i >= per_row ? (end - i) / per_row * per_row : end - i;
        const u32 rows = n >= per_row ? n / per_row : 1;
        clear_target_rows(*t, pat, y * 8, (y + rows) * 8, x * 8, n >= per_row ? t->w : (x + n) * 8);
        i += n;
    }
    mark_drawn(t);
    drop_displays_public(start, len);
    texcache_invalidate(t->addr, t->bytes);
    if (part_fills++ < 6)
        LOG("[gl] a fill %08x+%x: some tiles of %s target %08x %ux%u, on the GPU\n", start, len, t->depth ? "depth" : "colour", t->addr, t->w, t->h);
    check_gl("a fill of part of a target");
    return true;
}
bool gl_memory_fill(u32 start, u32 end, u32 value, u32 control) {
    state_valid = pipe_valid = false;
    if (!active || !gl_ready) return false;
    const u32 len = end - start;
    if (frame_log == 2) LOG("[frame] a memory fill %08x+%x, value %08x, control %x\n", start, len, value, control);
    // the fill's first 12 bytes: a whole number of pixels of 2, 3 and 4 bytes
    const u32 width = control & 0x100 ? 3 : control & 0x200 ? 4 : 2;
    u8 pat[12];
    for (u32 i = 0; i < 12; i++) pat[i] = (u8)(value >> (8 * (i % width)));
    // the target the fill is for (its memory exactly, as games clear a target), the one used last if two are; any other target over it must
    // be the same kind (an alias, gl_backend's get_target)
    Target *hit = nullptr;
    for (auto &t : targets)
        if (t->addr == start && len >= t->bytes && len < t->bytes + 64 && (!hit || t->last_use > hit->last_use)) hit = t.get();
    auto refused = [&](const char *why) {  // the fills left to the CPU, the first few (game B's menus: one every frame, 2026-12-03)
        static std::vector<u64> told;  // (each fill once: the same one every frame filled the log and hid the others, 2026-12-05)
        const u64 key = (u64)start << 32 | (len ^ (u32)(uintptr_t)why);
        if (told.size() < 16 && std::find(told.begin(), told.end(), key) == told.end()) {
            told.push_back(key);
            LOG("[gl] a fill %08x+%x left to the CPU: %s\n", start, len, why);
            for (auto &t : targets)
                if (overlaps(t->addr, t->bytes, start, len))
                    LOG("[gl]   over %s target %08x %ux%u format %u\n", t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt);
        }
        return false;
    };
    auto uniform = [&](const Target &t) {
        const u32 bpp = t.depth ? depth_bpp(t.fmt) : color_bpp(t.fmt);
        for (u32 i = bpp; i < 12; i++)
            if (pat[i] != pat[i % bpp]) return false;  // pixels that differ
        return true;
    };
    if (!hit) {
        // No target of the fill's size, but targets inside it (game B's character select clears 800 KB at 18320c00 every frame, a 256x320
        // colour target in it: brought back from memory at its next draw, 46 times a second, 2026-12-03): memory filled here, as the CPU
        // would, and each target the fill covers whole and evenly cleared on the GPU too, so it stays in step instead of an upload
        std::vector<Target *> in, stale;
        for (auto &t : targets)
            if (overlaps(t->addr, t->bytes, start, len)) {
                if (!t->synced && !t->gpu_newer) continue;  // (it holds nothing: from memory when it's drawn to again, whatever is done here)
                if (t->addr < start || t->addr + t->bytes > end) return fill_part(start, len, pat) || refused("no target there of its size");
                (uniform(*t) ? in : stale).push_back(t.get());
            }
        if (in.empty()) return false;  // (memory only: the CPU's)
        u8 *s = pptr(start);
        if (!s) return false;
        for (Target *t : in) t->gpu_newer = false;  // all of each replaced: nothing of theirs to keep
        for (Target *t : stale) t->gpu_newer = t->synced = false;  // (its pixels differ under this fill: from memory, filled below)
        drop_displays_public(start, len);
        for (u32 i = 0; i + width <= len; i += width) memcpy(s + i, pat, width);
        for (Target *t : in) {
            clear_target(*t, pat);
            t->synced = true;
            t->hash = hash_bytes(pptr(t->addr), t->bytes);
        }
        fills_on_gpu++;
        return true;
    }
    if (!uniform(*hit)) return refused("its pixels differ");
    // a target of the other kind over the same memory (game B: a 256x320 colour target in a 512x400 depth buffer's memory, the buffer cleared
    // every frame, so the fill was the CPU's and both targets came back from memory at every draw: 7 fps, 2026-12-03): cleared as well when
    // the fill covers all of it, its pixels then the fill's bytes as its own format reads them
    // Over part of it, a band of whole tile rows from where the fill starts is cleared in it (game B's character select clears a 256x320
    // colour target that is the first 160 rows of a 512x400 depth buffer's memory: refused, both targets came from memory 46 times a second)
    struct Band { Target *t; u32 r0, r1; };
    std::vector<Target *> other;
    std::vector<Band> bands;
    for (auto &t : targets)
        if (t.get() != hit && overlaps(t->addr, t->bytes, start, len) && t->depth != hit->depth) {
            // One that can't be cleared with it is out of date instead: it comes from memory, after hit's write-back, if it's drawn to
            // again (its own newer pixels outside the fill are written back before hit's, drawn before it). These refused the fill, and
            // a target the game had stopped using cost every later frame: game B, back in its menus after a fight, kept a 512x400 RGB565
            // target from the results screen over the block it clears, so each clear was the CPU's and two targets came from memory a
            // frame, 11 ms each: 30 fps from then on, the next fight too (console log, 2026-12-05).
            const bool inside = t->addr >= start && t->addr + t->bytes <= end;
            if (!uniform(*t)) {
                if (inside) t->gpu_newer = false;  // all of it replaced
                t->synced = false;
                continue;
            }
            if (inside) {
                other.push_back(t.get());
                continue;
            }
            const u32 bpp = t->depth ? depth_bpp(t->fmt) : color_bpp(t->fmt), row = t->w * 8 * bpp;
            const u32 b0 = std::max(start, t->addr) - t->addr, b1 = std::min(end, t->addr + t->bytes) - t->addr;
            if (!t->synced || b0 % row || b1 % row || b1 <= b0) {
                t->synced = false;
                continue;
            }
            bands.push_back({t.get(), b0 / row * 8, b1 / row * 8});
        }
    for (Target *t : other) {
        clear_target(*t, pat);
        t->synced = true;
        t->gpu_newer = false;  // (memory comes from hit, written back when it's needed)
    }
    for (const Band &b : bands) {  // its other rows its own, newer than memory or not as they were
        clear_target_rows(*b.t, pat, b.r0, b.r1);
        bands_cleared++;
    }
    clear_target(*hit, pat);
    hit->synced = true;
    hit->gpu_newer = true;  // (mark_drawn's, its aliases decided here)
    hit->seq = ++write_seq;
    hit->drawn_frame = g_frame;
    for (auto &t : targets) {  // its aliases: the ones inside the fill hold the fill too (memory does once hit is written back)
        if (!same_memory(*t, *hit)) continue;
        if (t->addr < start || t->addr + t->bytes > end) {
            const bool was_synced = t->synced;
            t->synced = false;  // out of date, its own newer pixels kept; unless:
            // a larger one the fill covers in whole rows of tiles (game Z3: a depth buffer's 64x128 is the first 16 rows of its 512x400): that
            // band cleared in it as well, so it stays in step instead of a write-back and an upload when it's drawn to next
            const u32 bpp = t->depth ? depth_bpp(t->fmt) : color_bpp(t->fmt), row = t->w * 8 * bpp;
            const u32 b0 = std::max(start, t->addr) - t->addr, b1 = std::min(start + hit->bytes, t->addr + t->bytes) - t->addr;
            if (was_synced && hit->addr >= t->addr && uniform(*t) && b0 % row == 0 && b1 % row == 0 && b1 > b0) {
                clear_target_rows(*t, pat, b0 / row * 8, b1 / row * 8);
                t->synced = true;
                bands_cleared++;
            }
            continue;
        }
        t->synced = false;  // (set again below if it's cleared)
        t->gpu_newer = false;  // all of it replaced
        if (uniform(*t)) {
            clear_target(*t, pat);
            t->synced = true;
        }
    }
    fills_on_gpu++;
    return true;
}

// a target cleared to a fill's pixel (gl_memory_fill); its memory rows row0 .. row1 - 1 only, if given
void clear_target(Target &tg, const u8 *pat) { clear_target_rows(tg, pat, 0, 0); }
void clear_target_rows(Target &tg, const u8 *pat, u32 row0, u32 row1, u32 col0, u32 col1) {
    const bool some_cols = col1 > col0 && col1 - col0 < tg.w;
    Target *hit = &tg;
    if (row1 > row0 || some_cols) whole(tg), tg.blank = false;
    else tg.q = 0, tg.blank = tg.fresh = true;
    const u64 f60_v0 = hit->version++;
    static GLuint cfbo;
    if (!cfbo) glGenFramebuffers(1, &cfbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, cfbo);
    if (row1 > row0) {  // memory rows from the top, GL's from the bottom
        const GLint S = (GLint)res_scale;
        glEnable(GL_SCISSOR_TEST);
        glScissor((GLint)(some_cols ? col0 : 0) * S, (GLint)(hit->h - row1) * S, (GLint)(some_cols ? col1 - col0 : hit->w) * S, (GLint)(row1 - row0) * S);
    } else {
        glDisable(GL_SCISSOR_TEST);
    }
    if (!hit->depth) {
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, hit->tex, 0);
        const u32 c = decode_pixel(cbuf_to_pixfmt(hit->fmt), pat);
        const GLfloat f[4] = {(c & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, ((c >> 16) & 255) / 255.0f, (c >> 24) / 255.0f};
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glClearBufferfv(GL_COLOR, 0, f);
    } else {
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, hit->tex, 0);
        float depth;
        GLint stencil = 0;
        if (hit->fmt == 0) {
            depth = (pat[0] | pat[1] << 8) / 65535.0f;
        } else {
            depth = (pat[0] | pat[1] << 8 | pat[2] << 16) / 16777215.0f;
            if (hit->fmt == 3) stencil = pat[3];
        }
        hit->st_zero = !stencil && (hit->st_zero || (row1 <= row0 && !some_cols));
        glDepthMask(GL_TRUE);
        glStencilMask(0xff);
        glClearBufferfi(GL_DEPTH_STENCIL, 0, depth, stencil);
    }
    glDisable(GL_SCISSOR_TEST);
    // (some columns only: not kept, and the version tells the 60 fps option that something else wrote the target)
    if (f60_want.load(std::memory_order_relaxed) && !f60_replaying && !some_cols) f60_record_fill(*hit, pat, row0, row1, f60_v0);
}

// ---------------------------------------------------------------- display images: the screens, straight from the GPU
// A display transfer from a render target (the finished frame, to the LCD's framebuffer) isn't done in guest memory: the GPU copies the
// part it reads, scaled as the transfer scales (game Z1 draws twice the width and averages pairs), into a texture of the LCD buffer's own, and
// gl_present draws the screens from those. Writing each frame back to guest memory took a wait for the GPU and a read of 768 KB of
// uncached memory, twice a frame (log, 2026-11-21: 400-600 write-backs every 10 s, the GPU thread 80-93% busy). The copy is needed
// because the game draws its next frame into the same target before this one is shown.
namespace {
struct Display {
    u32 s = 1;                       // the scale it was made at (its texture is s times out_w x out_h)
    u32 out_addr = 0, out_size = 0;  // the LCD buffer, physical
    u32 vaddr = 0;                   // the same, as the LCD registers name it
    u32 out_w = 0, out_h = 0;        // pixels a line, lines (after scaling)
    u32 out_fmt = 0;
    bool flip = false;
    GLuint tex = 0;                  // out_w x out_h, GL row 0 = the last line in the transfer's input order
    u64 hash = 0;                    // of guest memory there when it was made: a CPU write changes it
    bool in_memory = false;          // also written to guest memory (someone read it)
    float wider = 1;                 // (the bottom screen) how much more than its 4:3 the picture has (vertex.cpp's bottom_state)
};
std::vector<Display> displays;
GLuint disp_fbo, src_fbo;
u32 deferred_count, materialized_count;

// The display image the LCD's framebuffer address is in, and how far in: its line and the pixel in that line. A game whose buffers are
// larger than the screen (256x416 for the 240x400 top screen, one game, 2026-12-09) gives the LCD an address inside the buffer its
// transfers fill; looked up by the buffer's start alone, that screen was read from guest memory, which no transfer had written: black, or
// the one picture a resolution change had brought there.
Display *display_at(u32 vaddr, u32 *line0, u32 *pixel0) {
    *line0 = *pixel0 = 0;
    for (auto &d : displays) {
        if (!d.vaddr || vaddr < d.vaddr || vaddr - d.vaddr >= d.out_size) continue;
        const u32 off = vaddr - d.vaddr, bpp = pixel_bytes(d.out_fmt), line = d.out_w * bpp;
        if (off % bpp) continue;
        *line0 = off / line, *pixel0 = off % line / bpp;
        return &d;
    }
    return nullptr;
}

// the transfer done after all, in guest memory: something reads the LCD buffer
void materialize(Display &d) {
    u8 *dst = pptr(d.out_addr);
    if (!dst || d.in_memory) return;
    pixels.resize((size_t)d.out_w * d.out_h);
    GLuint src = d.tex;
    if (d.s > 1) {
        src = native_tex(false, d.out_w, d.out_h);
        blit_tex(d.tex, d.out_w * d.s, d.out_h * d.s, src, d.out_w, d.out_h, false, false);
    }
    glBindFramebuffer(GL_READ_FRAMEBUFFER, disp_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, d.out_w, d.out_h, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    const u32 obpp = pixel_bytes(d.out_fmt);
    for (u32 oy = 0; oy < d.out_h; oy++) {
        const u32 y = d.flip ? d.out_h - 1 - oy : oy;  // the input's line in memory order
        const u32 *row = pixels.data() + (size_t)(d.out_h - 1 - y) * d.out_w;
        for (u32 x = 0; x < d.out_w; x++) encode_pixel(d.out_fmt, row[x], dst + (x + oy * d.out_w) * obpp);
    }
    d.in_memory = true;
    d.hash = hash_bytes(dst, d.out_size);
    materialized_count++;
}

void drop_displays(u32 paddr, u32 size, bool definite) {
    for (size_t i = 0; i < displays.size();) {
        Display &d = displays[i];
        const bool hit = overlaps(d.out_addr, d.out_size, paddr, size) &&
                         (definite || hash_bytes(pptr(d.out_addr), d.out_size) != d.hash);
        if (hit) {
            glDeleteTextures(1, &d.tex);
            displays.erase(displays.begin() + i);
        } else {
            i++;
        }
    }
}

const char *present_vs = shader_text::present_vs;
// a display image: screen (sx, sy) is the LCD buffer's line sx, pixel out_w - 1 - sy (the 3DS's LCDs are portrait panels)
const char *present_fs_gpu = shader_text::present_fs_gpu;
// a screen the CPU made (guest memory, converted): rows top to bottom
const char *present_fs_cpu = shader_text::present_fs_cpu;
GLuint prog_gpu, prog_cpu, cpu_tex[2], present_vao;
GLuint link(const char *vs, const char *fs);
u64 depth_colour_passes;  // for the log

// the presenting shaders' block (binding 2): uP and uS; its last number, the quarter turns of the screen being placed (present_vs_turn)
GLint present_turn;
std::atomic<int> fsr_mode{0};  // gl_set_fsr
GLuint fsr_tex, fsr_fbo, prog_easu, prog_rcas, prog_fsr_light;
GLuint smooth_sampler;     // linear, held at the edges: the screens are read with it
int fsr_tex_w, fsr_tex_h;  // (the window's size when it was made)
int overlay_at[4] = {0, 0, 1280, 720};  // gl_overlay_bounds
void present_uniforms(GLint a, GLint b, GLint c, GLint d, GLint scale, GLint pixel0 = 0, GLint line0 = 0) {
    const GLint v[8] = {a, b, c, d, scale, pixel0, line0, present_turn};
    const Upload u = stream(GL_UNIFORM_BUFFER, v, sizeof v, (u32)ubo_align, ubo);
    glBindBufferRange(GL_UNIFORM_BUFFER, 2, u.buf, u.off, sizeof v);
}

// the FSR 1 shaders' block (binding 2): where the screen is in its image (uA, uB: shader_text.h), the quarter turns (present_vs_turn),
// then uR: the size, how much to sharpen
struct FsrBlock {
    float at[4] = {};
    GLint q[4] = {};
    float r[4] = {};
    float way[4] = {};
};
void fsr_uniforms(const FsrBlock &v) {
    const Upload u = stream(GL_UNIFORM_BUFFER, &v, sizeof v, (u32)ubo_align, ubo);
    glBindBufferRange(GL_UNIFORM_BUFFER, 2, u.buf, u.off, sizeof v);
}

GLuint link(const char *vs, const char *fs) {
    GLuint v = compile(GL_VERTEX_SHADER, vs, "present vertex"), f = compile(GL_FRAGMENT_SHADER, fs, "present fragment");
    GLuint p = glCreateProgram();
    glAttachShader(p, v);
    glAttachShader(p, f);
    glLinkProgram(p);
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

// (ensure_synced's: a colour target's pixels from another over the same memory)
void alias_blit(Target &src, Target &dst) {
    whole(src), whole(dst);
    dst.blank = false;
    static GLuint prog, fbo;
    if (!prog) {
        static const char *fs = shader_text::alias_fs;
        prog = link(present_vs, fs);
        glGenFramebuffers(1, &fbo);
    }
    const GLint S = (GLint)res_scale, tile = (GLint)(64 * color_bpp(src.fmt));
    GLint vao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    if (!present_vao) glGenVertexArrays(1, &present_vao);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst.tex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, (GLsizei)dst.w * S, (GLsizei)dst.h * S);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_COLOR_LOGIC_OP);
    glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src.tex);
    glBindSampler(0, 0);
    glBindVertexArray(present_vao);
    glUseProgram(prog);
    const GLint v[8] = {(GLint)src.w / 8, (GLint)src.h, (GLint)(src.bytes / (u32)tile), S,
                        (GLint)dst.w / 8, (GLint)dst.h, (GLint)(((s64)dst.addr - (s64)src.addr) / tile), 0};
    const Upload u = stream(GL_UNIFORM_BUFFER, v, sizeof v, (u32)ubo_align, ubo);
    glBindBufferRange(GL_UNIFORM_BUFFER, 2, u.buf, u.off, sizeof v);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);
    glBindVertexArray((GLuint)vao);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDrawBuffer(GL_BACK);
    state_valid = pipe_valid = false;
    alias_blits++;
    check_gl("a target from another over the same memory");
}

// A D24S8 depth target as the RGBA8 texture its memory reads as: each pixel's bytes are depth bits 0-7, 8-15, 16-23 and the stencil, which
// an RGBA8 texel decodes as A, B, G and R. Two full-screen passes into a colour texture of the target's size (the depth, then the stencil,
// through GL_DEPTH_STENCIL_TEXTURE_MODE), again only when the target has changed.
void depth_colour_update(Target &t) {
    whole(t);
    const u32 S = res_scale;
    if (t.dcol_tex && t.dcol_scale == S && t.dcol_version == t.version) return;
    static GLuint fbo, prog_d, prog_s;
    if (!prog_d) {
        static const char *fs_d = shader_text::depth_colour_fs, *fs_s = shader_text::stencil_colour_fs;
        prog_d = link(present_vs, fs_d);
        prog_s = link(present_vs, fs_s);
        glGenFramebuffers(1, &fbo);
    }
    if (!t.dcol_tex || t.dcol_scale != S) {
        if (t.dcol_tex) glDeleteTextures(1, &t.dcol_tex);
        glGenTextures(1, &t.dcol_tex);
        glBindTexture(GL_TEXTURE_2D, t.dcol_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, t.w * S, t.h * S);
        t.dcol_scale = S;
    }
    GLint vao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vao);
    if (!present_vao) glGenVertexArrays(1, &present_vao);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_TEXTURE_2D, 0, 0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.dcol_tex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0, 0, (GLsizei)(t.w * S), (GLsizei)(t.h * S));
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_CULL_FACE);
    glDisable(GL_COLOR_LOGIC_OP);
    glDepthMask(GL_FALSE);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glBindSampler(0, 0);
    glBindVertexArray(present_vao);
    glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
    glColorMask(GL_FALSE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(prog_d);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_STENCIL_INDEX);
    glColorMask(GL_TRUE, GL_FALSE, GL_FALSE, GL_FALSE);
    glUseProgram(prog_s);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(0);
    glBindVertexArray((GLuint)vao);
    state_valid = pipe_valid = false;
    t.dcol_version = t.version;
    depth_colour_passes++;
    check_gl("a depth target made colour");
}

}  // namespace

// ---------------------------------------------------------------- 60 fps: the kept frame drawn again (f60_record_draw above)
namespace {
struct F60Twin {
    std::unique_ptr<Target> t;
    u32 scale = 0;
    bool used = false;  // (in this replay)
};
std::vector<F60Twin> f60_twins;  // (each Target kept for good once made: fbos are keyed by its address)

void f60_forget_fbos(const Target *t) {
    for (auto it = fbos.begin(); it != fbos.end();) {
        const u32 c = (u32)(it->first >> 32), d = (u32)it->first;
        if (c == (u32)(uintptr_t)t || d == (u32)(uintptr_t)t) {
            glDeleteFramebuffers(1, &it->second);
            it = fbos.erase(it);
        } else {
            ++it;
        }
    }
}

// a target of our own of that kind for this replay, one for each target drawn again
Target *f60_twin(u32 w, u32 h, u32 fmt, bool depth) {
    for (auto &x : f60_twins)
        if (!x.used && x.scale == res_scale && x.t->w == w && x.t->h == h && x.t->fmt == fmt && x.t->depth == depth) {
            x.used = true;
            return x.t.get();
        }
    F60Twin *slot = nullptr;
    if (f60_twins.size() < 6) {
        f60_twins.emplace_back();
        slot = &f60_twins.back();
        slot->t = std::make_unique<Target>();
    } else {
        for (auto &x : f60_twins)
            if (!x.used) slot = &x;
        if (!slot) return nullptr;
    }
    Target &t = *slot->t;
    if (t.tex) {
        f60_forget_fbos(&t);
        glDeleteTextures(1, &t.tex);
    }
    t.addr = 0, t.w = w, t.h = h, t.fmt = fmt, t.depth = depth, t.bytes = w * h * (depth ? depth_bpp(fmt) : color_bpp(fmt));
    t.synced = true;  // (ensure_synced leaves it be)
    glGenTextures(1, &t.tex);
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
    if (depth) glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH24_STENCIL8, w * res_scale, h * res_scale, 0, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, nullptr);
    else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w * res_scale, h * res_scale, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    slot->scale = res_scale;
    slot->used = true;
    return &t;
}

// the option turned off, or the resolution changed: the twins, the picture and the kept frames let go
void f60_drop_twins() {
    for (auto &x : f60_twins) {
        f60_forget_fbos(x.t.get());
        if (x.t->tex) glDeleteTextures(1, &x.t->tex);
    }
    f60_twins.clear();
    for (F60Pic &p : f60_pics) {
        if (p.tex) glDeleteTextures(1, &p.tex);
        p = F60Pic{};
    }
    f60_reset_frames();
}

F60Pic &f60_pic(int slot, u32 w, u32 h) {
    F60Pic &p = f60_pics[slot];
    if (p.tex && p.w == w && p.h == h) return p;
    if (p.tex) glDeleteTextures(1, &p.tex);
    p = F60Pic{};
    p.w = w, p.h = h;
    glGenTextures(1, &p.tex);
    glBindTexture(GL_TEXTURE_2D, p.tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return p;
}

enum { F60_NO_FRAMES, F60_SEEN, F60_STEREO, F60_FULL, F60_CACHES, F60_DISPLAY, F60_NO_CLEAR, F60_OTHER_WRITES, F60_DEPTH, F60_ODD_DRAW,
       F60_TWINS, F60_CUT, F60_SAMPLED, F60_REASONS };
const char *const k_f60_not[F60_REASONS] = {
    "no two frames kept yet", "no new frame since the last one", "the game draws an image for each eye", "a frame with too many draws",
    "textures or vertex programs freed meanwhile, or the resolution changed", "the top screen doesn't show the kept frame",
    "the top screen's target drawn to again after its transfer", "something else wrote the top screen's target (a draw the CPU shaded, a copy)",
    "its depth buffer can't be followed through the frame", "a geometry shader's or an outline's draw", "no targets of our own for it",
    "another scene or another camera than the frame before", "a picture it draws with was drawn to again"};
bool f60_fail(int why) {
    f60_not[why]++;
    static u32 told[F60_REASONS];
    if (told[why] < 3) {
        told[why]++;
        LOG("[fps60] no in-between frame: %s\n", k_f60_not[why]);
    }
    return false;
}

// the picture at t (0 the frame before, 1 the last one), into f60_pics[slot]; a frame's first is slot 0's
bool f60_make(u32 top_vaddr, float t, int slot) {
    if (f60_last < 0 || f60_prev < 0) return f60_fail(F60_NO_FRAMES);
    u32 l0, p0;
    Display *dsp = display_at(top_vaddr, &l0, &p0);
    // (the last frame ended may have come since the swap, and be the next one shown: the frame before it is then the one on the screen)
    const bool early = f60_older >= 0 && dsp && f60_frames[f60_last].ops.back().out_paddr != dsp->out_addr &&
                       f60_frames[f60_prev].ops.back().out_paddr == dsp->out_addr;
    F60Frame &N = f60_frames[early ? f60_prev : f60_last], &P = f60_frames[early ? f60_older : f60_prev];
    static u64 done_seq;
    if ((N.seq == done_seq) == (slot == 0) || g_frame > N.closed_at + 3) return f60_fail(F60_SEEN);
    done_seq = N.seq;  // (one try a frame)
    if (g_frame < f60_stereo_until) return f60_fail(F60_STEREO);
    if (N.full || P.full) return f60_fail(F60_FULL);
    if (N.scale != res_scale || P.scale != res_scale || N.tex_gen != g_texcache_erased || N.prog_gen != g_shader_cache_flushes)
        return f60_fail(F60_CACHES);
    const int nx = (int)N.ops.size() - 1;
    const F60Op &X = N.ops[nx];  // the top screen's transfer
    if (!dsp || dsp->in_memory || dsp->out_addr != X.out_paddr || l0 || p0 || dsp->s != res_scale || dsp->out_w != X.out_w || dsp->out_h != X.out_h)
        return f60_fail(F60_DISPLAY);
    // its source target's last whole clear before the transfer, and from there only kept draws and fills, one after another
    const u64 S = X.c_uid;
    auto live = [&](u64 uid) -> Target * {
        for (auto &t : targets)
            if (t->uid == uid) return t.get();
        return nullptr;
    };
    // Where the window starts: the source target's last whole clear before the transfer, or, in a game that clears nothing (it draws
    // over the whole picture each frame), the frame's start, the twin then beginning as a copy of the target's own pixels (frame N's
    // final picture: whatever the window's draws cover is drawn again, the rest is N's). From there only kept draws and fills, one after
    // another.
    int L = -1;
    for (int i = nx - 1; i >= 0 && L < 0; i--)
        if (N.ops[i].kind == F60_FILL && N.ops[i].c_uid == S && N.ops[i].row1 <= N.ops[i].row0) L = i;
    // Where the target has been drawn to since (a game that goes on to its next frame at once), the same pixels are still in the screen's
    // image, the rows the transfer took, which are all that is shown.
    Target *realS = nullptr;
    if (L < 0) {
        realS = live(S);
        if (!realS || realS->version != X.c_v1 || !realS->tex) {
            realS = nullptr;
            if (X.linear || X.out_w0 != X.out_w || X.out_h0 != X.out_h || !dsp->tex) return f60_fail(F60_NO_CLEAR);
        }
    }
    struct Dep {
        u64 uid;
        int first, init;  // init: its whole clear, or -1 (a copy of its own pixels)
        u32 w, h, fmt;
        Target *twin, *real;
    } deps[4];
    int nd = 0;
    u64 v = 0;
    bool have_v = L >= 0;
    if (have_v) v = N.ops[L].c_v1;
    for (int i = L + 1; i < nx; i++) {
        const F60Op &o = N.ops[i];
        if (o.kind == F60_XFER || o.c_uid != S) continue;
        if (have_v && o.c_v0 != v) return f60_fail(F60_OTHER_WRITES);
        have_v = true;
        v = o.c_v1;
        if (o.kind != F60_DRAW) continue;
        if (!N.draws[o.draw].replayable) return f60_fail(F60_ODD_DRAW);
        if (!o.d_uid) continue;
        bool have = false;
        for (int k = 0; k < nd; k++) have |= deps[k].uid == o.d_uid;
        if (have) continue;
        if (nd == 4) return f60_fail(F60_DEPTH);
        deps[nd++] = {o.d_uid, i, -1, o.w, o.h, o.dfmt, nullptr, nullptr};
    }
    if (!have_v || v != X.c_v0) return f60_fail(F60_OTHER_WRITES);  // (nothing drawn, or written after its last kept draw)
    // each depth buffer those draws use: from its last whole clear before the first of them (or, with none, from the frame's start
    // as a copy of its own pixels), written only by them and by fills
    for (int k = 0; k < nd; k++) {
        const u64 D = deps[k].uid;
        int j = deps[k].first - 1;
        for (; j >= 0; j--) {
            const F60Op &o = N.ops[j];
            if (o.kind == F60_FILL && o.c_uid == D) {
                if (o.row1 > o.row0) return f60_fail(F60_DEPTH);
                break;
            }
            if (o.kind == F60_DRAW && o.d_uid == D && o.d_v1 != o.d_v0) return f60_fail(F60_DEPTH);
        }
        deps[k].init = j;
        bool have_dv = j >= 0;
        u64 dv = have_dv ? N.ops[j].c_v1 : 0;
        for (int i = j + 1; i < nx; i++) {
            const F60Op &o = N.ops[i];
            if (o.kind == F60_FILL && o.c_uid == D) {
                if (have_dv && o.c_v0 != dv) return f60_fail(F60_DEPTH);
                have_dv = true, dv = o.c_v1;
            } else if (o.kind == F60_DRAW && o.d_uid == D) {
                if ((have_dv && o.d_v0 != dv) || ((o.c_uid != S || i <= L) && o.d_v1 != o.d_v0)) return f60_fail(F60_DEPTH);
                have_dv = true, dv = o.d_v1;
            }
        }
        if (j < 0) {
            deps[k].real = live(D);
            // Its own pixels are the frame's last ones: right only where the frame writes none of them. One that does needs nothing of
            // what was there when it clears it with a draw of its own, the first one, over all of it (a game that clears nothing with a
            // fill: 2026-12-16)
            bool writes = false, over = false;
            for (int i = 0; i < nx; i++)
                if (N.ops[i].kind == F60_DRAW && N.ops[i].d_uid == D) {
                    const DrawState &z = N.draws[N.ops[i].draw].ds;
                    if (!writes && z.depth_write)
                        over = (!z.depth_test || z.depth_func == 1) && std::fabs(z.vp_hw) * 2 >= deps[k].w && std::fabs(z.vp_hh) * 2 >= deps[k].h;
                    writes |= z.depth_write;
                }
            if (over || !deps[k].real || deps[k].real->version != dv || !deps[k].real->tex) deps[k].real = nullptr;
            if (!over && (writes || !deps[k].real)) return f60_fail(F60_DEPTH);
        }
    }
    // what is done again, in order: the depth buffers' first clears, then the window
    static std::vector<int> plan;
    plan.clear();
    for (int k = 0; k < nd; k++)
        if (deps[k].init >= 0 && deps[k].init < L) plan.push_back(deps[k].init);
    for (int i = std::max(L, 0); i < nx; i++) {
        const F60Op &o = N.ops[i];
        if (o.kind == F60_XFER) continue;
        bool want = o.c_uid == S;
        for (int k = 0; k < nd; k++) want |= o.kind == F60_FILL && o.c_uid == deps[k].uid && i >= deps[k].init;  // (its clear may come after the window starts)
        if (want) plan.push_back(i);
    }
    // each draw's uniforms at t, from the same draw of the frame before. Where most have none, or their transforms are too far apart to
    // be one motion, the scene or the camera is another one: no picture, as it would hold half of each
    if (slot == 0) f60_pair_up(P, N);
    if (f60_pair.size() != N.draws.size()) return f60_fail(F60_CUT);
    struct Mixed {
        float f[96][4];
    };
    static std::vector<Mixed> mixed;
    mixed.resize(plan.size());
    u32 draws = 0, matched = 0, blended = 0, far_apart = 0;
    for (size_t k = 0; k < plan.size(); k++) {
        const F60Op &o = N.ops[plan[k]];
        if (o.kind == F60_FILL) continue;
        const F60Draw &r = N.draws[o.draw];
        draws++;
        const int was = f60_pair[o.draw];
        if (was < 0) {
            memcpy(mixed[k].f, r.f, sizeof r.f);
            continue;
        }
        matched++;
        unsigned cuts = 0;
        const unsigned n = fps60::blend_uniforms(P.draws[was].f, r.f, t, mixed[k].f, &cuts);
        blended += n != 0;
        far_apart += cuts && !n;
    }
    if (draws >= 12 && (matched * 3 < draws || far_apart > blended)) return f60_fail(F60_CUT);

    for (int i : plan) {  // (the pictures its draws sample must still be there)
        if (N.ops[i].kind != F60_DRAW) continue;
        for (const auto &x : N.draws[N.ops[i].draw].samp)
            if (x.uid && !x.self && x.snap < 0) return f60_fail(F60_SAMPLED);
    }
    for (auto &x : f60_twins) x.used = false;
    Target *tS = f60_twin(X.w, X.h, X.fmt, false);
    if (!tS) return f60_fail(F60_TWINS);
    for (int k = 0; k < nd; k++)
        if (!(deps[k].twin = f60_twin(deps[k].w, deps[k].h, deps[k].fmt, true))) return f60_fail(F60_TWINS);
    {  // the twins with no clear of their own begin as their target's pixels
        const GLsizei Sc = (GLsizei)res_scale;
        if (realS) glCopyImageSubData(realS->tex, GL_TEXTURE_2D, 0, 0, 0, 0, tS->tex, GL_TEXTURE_2D, 0, 0, 0, 0, X.w * Sc, X.h * Sc, 1);
        else if (L < 0)
            glCopyImageSubData(dsp->tex, GL_TEXTURE_2D, 0, 0, 0, 0, tS->tex, GL_TEXTURE_2D, 0, 0, (GLint)(X.h - X.row0 - X.out_h0) * Sc, 0, X.out_w * Sc,
                               X.out_h * Sc, 1);
        for (int k = 0; k < nd; k++)
            if (deps[k].real)
                glCopyImageSubData(deps[k].real->tex, GL_TEXTURE_2D, 0, 0, 0, 0, deps[k].twin->tex, GL_TEXTURE_2D, 0, 0, 0, 0, deps[k].w * Sc,
                                   deps[k].h * Sc, 1);
    }
    auto twin_of = [&](u64 uid) -> Target * {
        if (uid == S) return tS;
        for (int k = 0; k < nd; k++)
            if (deps[k].uid == uid) return deps[k].twin;
        return nullptr;
    };
    if (raster_batch_nonempty()) raster_flush();  // (the next frame's, drawn first, as it came)
    static V4 save_f[96], save_def[16];
    static bool save_b[16];
    static u8 save_i[4][4];
    static float save_left[16][4];
    memcpy(save_f, g.vs.f, sizeof save_f), memcpy(save_def, g.default_attr, sizeof save_def);
    memcpy(save_b, g.vs.b, sizeof save_b), memcpy(save_i, g.vs.i, sizeof save_i), memcpy(save_left, shader_left, sizeof save_left);
    const int log_was = frame_log;
    frame_log = 0;
    f60_replaying = true;
    f60_rep_bytes = N.bytes.data();
    f60_rep_snaps = N.snaps.data();
    for (size_t k = 0; k < plan.size(); k++) {
        const F60Op &o = N.ops[plan[k]];
        if (o.kind == F60_FILL) {
            if (Target *t = twin_of(o.c_uid)) clear_target_rows(*t, o.pat, o.row0, o.row1);
            continue;
        }
        const F60Draw &r = N.draws[o.draw];
        memcpy(g.vs.f, mixed[k].f, sizeof g.vs.f);
        memcpy(g.vs.b, r.b, sizeof r.b), memcpy(g.vs.i, r.i, sizeof r.i);
        memcpy(g.default_attr, r.def, sizeof r.def), memcpy(shader_left, r.left, sizeof r.left);
        f60_rep = &r;
        f60_rep_c = tS;
        f60_rep_dt = o.d_uid ? twin_of(o.d_uid) : nullptr;
        tS->version++;  // (what samples the twin itself sees the draws before it: padded_texture)
        Gx2Draw d = r.d;
        d.ds = &r.ds;
        if (!gl_draw(d)) f60_draw_fail++;
    }
    f60_rep = nullptr;
    f60_replaying = false;
    frame_log = log_was;
    memcpy(g.vs.f, save_f, sizeof save_f), memcpy(g.default_attr, save_def, sizeof save_def);
    memcpy(g.vs.b, save_b, sizeof save_b), memcpy(g.vs.i, save_i, sizeof save_i), memcpy(shader_left, save_left, sizeof save_left);

    // the transfer, from the twin, into a picture of our own of the display image's size
    const GLint Sc = (GLint)res_scale;
    F60Pic &pic = f60_pic(slot, X.out_w * res_scale, X.out_h * res_scale);
    pic.out_w = X.out_w, pic.out_h = X.out_h, pic.scale = res_scale, pic.pixel0 = pic.line0 = 0, pic.flip = dsp->flip;
    if (!src_fbo) glGenFramebuffers(1, &src_fbo);
    if (!disp_fbo) glGenFramebuffers(1, &disp_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tS->tex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, disp_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, pic.tex, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const GLint y0 = (GLint)(tS->h - X.row0 - X.out_h0);
    glBlitFramebuffer(0, y0 * Sc, X.out_w0 * Sc, (y0 + X.out_h0) * Sc, 0, 0, X.out_w * Sc, X.out_h * Sc, GL_COLOR_BUFFER_BIT,
                      X.linear ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    state_valid = pipe_valid = false;
    check_gl("the 60 fps option's in-between frame");
    f60_made++;
    f60_draws += draws, f60_matched += matched, f60_blended += blended;
    static u32 told;
    if (told < 3) {
        told++;
        LOG("[fps60] an in-between frame: %u draws drawn again (of %zu kept, %zu operations), %u matched to the frame before, %u with a "
            "transform blended\n", draws, N.draws.size(), N.ops.size(), matched, blended);
    }
    return true;
}
}  // namespace

// (any thread) the per-game option: frames are kept while it isn't 0. When each picture is shown is the frontend's
void gl_fps60_set(int mode) { f60_want = mode != 0; }
// (the GPU thread) the next gl_present shows this picture on the top screen in place of the game's, that once: 0 to 2 the in-between
// ones gl_fps60_blend made, 3 the one gl_fps60_hold kept
void gl_fps60_show(int slot) { f60_show = slot >= 0 && slot < F60_PICS && f60_pics[slot].tex ? slot : -1; }
// (the GPU thread) the top screen's image as it is now, at top_vaddr, kept to be shown later (picture 3): the game draws over it meanwhile.
// False: it isn't the GPU's (the game made it in memory)
bool gl_fps60_hold(u32 top_vaddr) {
    if (!active || !gl_ready || !f60_want.load(std::memory_order_relaxed)) return false;
    u32 l0, p0;
    const Display *d = display_at(top_vaddr, &l0, &p0);
    if (!d || d->in_memory || !d->tex) return false;
    const u32 w = d->out_w * d->s, h = d->out_h * d->s;
    F60Pic &p = f60_pic(F60_HELD, w, h);
    p.out_w = d->out_w, p.out_h = d->out_h, p.scale = d->s, p.pixel0 = p0, p.line0 = l0, p.flip = d->flip;
    glCopyImageSubData(d->tex, GL_TEXTURE_2D, 0, 0, 0, 0, p.tex, GL_TEXTURE_2D, 0, 0, 0, 0, w, h, 1);
    check_gl("the 60 fps option's frame kept");
    return true;
}
// (the GPU thread, before gl_present, at a VBlank where the game shows a new frame) an in-between picture of the top screen, which shows
// at top_vaddr, t of the way from the frame before to this one, into picture slot (0 first, then any more of the same frame). False: not
// made (the log says why)
bool gl_fps60_blend(u32 top_vaddr, float t, int slot) {
    if (!active || !gl_ready || !f60_want.load(std::memory_order_relaxed)) return false;
    const bool made = f60_make(top_vaddr, t, slot);
    static u64 last_log;
    if (g_frame >= last_log + 600) {
        last_log = g_frame;
        char why[400];
        int n = 0;
        why[0] = 0;
        for (int i = 0; i < F60_REASONS; i++)
            if (f60_not[i] && n < (int)sizeof why - 80) n += snprintf(why + n, sizeof why - n, "%s%u %s", n ? ", " : "", f60_not[i], k_f60_not[i]);
        LOG("[fps60] last 10 s: %u in-between frames; draws drawn again %llu, matched %llu, with a transform blended %llu, failed %u%s%s\n",
            f60_made, (unsigned long long)f60_draws, (unsigned long long)f60_matched, (unsigned long long)f60_blended, f60_draw_fail,
            n ? "; not made: " : "", why);
        f60_made = f60_draw_fail = 0;
        f60_draws = f60_matched = f60_blended = 0;
        memset(f60_not, 0, sizeof f60_not);
    }
    return made;
}

// (the GPU thread, before gl_present) how much more than its 4:3 the bottom screen's picture has, which shows at vaddr
float gl_bottom_wider(u32 vaddr) {
    u32 l0, p0;
    const Display *d = active && gl_ready ? display_at(vaddr, &l0, &p0) : nullptr;
    return d ? d->wider : 1;
}

void materialize_displays(u32 paddr, u32 size) {
    for (auto &d : displays)
        if (!d.in_memory && overlaps(d.out_addr, d.out_size, paddr, size)) materialize(d);
}
void drop_displays_public(u32 paddr, u32 size) { drop_displays(paddr, size, true); }

// A display transfer with a tiled output is a picture made into a texture (game Z3's effects: its frame, halved, every frame in places), not
// a screen. Done by the CPU it was a write-back of the whole frame (the GPU drained), a conversion and a texture upload (log, 2026-11-21: up
// to 465 write-backs in 10 s, the opening scenes heavy with nothing in them; and the crash, in Mesa's allocator under glReadPixels). The
// GPU draws it into a colour target at the destination instead, which the texture unit samples where it lies (target_at) and which goes
// to memory only if the CPU reads it.
u32 tex_transfers;  // for the log
bool transfer_to_target(Target &src, u32 row0, u32 out_paddr, u32 out_w0, u32 out_h0, u32 out_fmt, bool flip, u32 scaling, u32 out_size) {
    const u32 hs = scaling != 0, vs = scaling == 2;
    const u32 w = out_w0 >> hs, h = out_h0 >> vs;
    if (!w || !h || (w & 7) || (h & 7) || w > 1024 || h > 1024) return false;
    const u32 fmt = cbuf_to_pixfmt(out_fmt);  // the transfer's format as a colour buffer's (the map is its own inverse)
    // (The output over the input's own memory, a picture halved in place: the destination is a target beside the source, an alias of it.
    // Made in memory by the CPU before, the GPU drained; the glow of one game's battles, every frame, 2026-12-16)
    src.last_use = ++target_uses;  // (get_target drops the one used longest ago over memory with eight: never the source)
    drop_displays(out_paddr, out_size, true);
    Target *dst = get_target(out_paddr, w, h, fmt, false);
    if (dst == &src) return false;
    whole(src), replaced(*dst);
    for (auto &t : targets)  // all of it replaced: aliases inside it keep nothing of their own
        if (same_memory(*t, *dst) && t->addr >= dst->addr && t->addr + t->bytes <= dst->addr + dst->bytes) t->gpu_newer = false;
    dst->gpu_newer = false;
    if (!src_fbo) glGenFramebuffers(1, &src_fbo);
    if (!disp_fbo) glGenFramebuffers(1, &disp_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src.tex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, disp_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, dst->tex, 0);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    // memory rows row0 .. row0 + out_h0 - 1 of the input into rows 0 .. h - 1 of the output (the other way up with flip); GL's rows count
    // from the bottom in both
    const GLint y0 = (GLint)(src.h - row0 - out_h0), S = (GLint)res_scale;
    glBlitFramebuffer(0, y0 * S, out_w0 * S, (y0 + out_h0) * S, 0, flip ? h * S : 0, w * S, flip ? 0 : h * S, GL_COLOR_BUFFER_BIT,
                      hs || vs ? GL_LINEAR : GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glDrawBuffer(GL_BACK);
    dst->synced = true;
    mark_drawn(dst);
    texcache_invalidate(out_paddr, out_size);
    tex_transfers++;
    check_gl("a display transfer into a texture");
    return true;
}

bool metal_defer_transfer(u32 in_paddr, u32 out_paddr, u32 in_dims, u32 out_dims, u32 flags, u32 out_size) {
    state_valid = pipe_valid = false;
    if (!active || !gl_ready) return false;
    const u32 in_w = in_dims & 0xffff;
    const u32 out_w0 = out_dims & 0xffff, out_h0 = out_dims >> 16;
    const u32 in_fmt = (flags >> 8) & 7, out_fmt = (flags >> 12) & 7, scaling = (flags >> 24) & 3;
    const bool flip = flags & 1, in_linear = (flags >> 1) & 1, dont_swizzle = (flags >> 5) & 1;
    if (frame_log == 2)
        LOG("[frame] a display transfer %08x %ux%u -> %08x %ux%u, flags %08x\n", in_paddr, in_w, in_dims >> 16, out_paddr, out_w0, out_h0, flags);
    // one left to memory that reads what the GPU drew: the first few kinds, with the targets over its input. Each is a target read from
    // the GPU (the GPU drained) and the conversion on this thread; one game's battles have one a frame, 26 ms of its 33 (2026-12-05).
    auto through_memory = [&](const char *why) {
        const u32 in_bytes = in_w * (in_dims >> 16) * color_bpp(cbuf_to_pixfmt(in_fmt > 4 ? 0 : in_fmt));
        bool drawn = false;
        for (auto &t : targets) drawn |= t->gpu_newer && overlaps(t->addr, t->bytes, in_paddr, in_bytes);
        static std::vector<u64> seen;
        const u64 key = (u64)in_paddr << 32 ^ out_paddr ^ (u64)flags << 20;
        if (drawn && seen.size() < 12 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
            seen.push_back(key);
            LOG("[gl] display transfer %08x %ux%u -> %08x %ux%u, flags %08x, through memory: %s\n", in_paddr, in_w, in_dims >> 16, out_paddr, out_w0,
                out_h0, flags, why);
            for (auto &t : targets)
                if (overlaps(t->addr, t->bytes, in_paddr, in_bytes) || overlaps(t->addr, t->bytes, out_paddr, out_size))
                    LOG("[gl]   over its %s: %s target %08x %ux%u format %u, %s, %s\n", overlaps(t->addr, t->bytes, in_paddr, in_bytes) ? "input" : "output",
                        t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt, t->synced ? "synced" : "not synced",
                        t->gpu_newer ? "ahead of memory" : "as memory");
        }
        return false;
    };
    if (in_linear || scaling > 2 || out_fmt > 4 || (dont_swizzle && !effects_on)) return through_memory("its flags");
    // the colour target it reads, from one of its tile rows on
    Target *src = nullptr;
    u32 row0 = 0;
    for (auto &t : targets) {
        if (t->depth || !t->synced || t->w != in_w || cbuf_to_pixfmt(t->fmt) != in_fmt || in_paddr < t->addr) continue;
        const u32 line = t->w * color_bpp(t->fmt), off = in_paddr - t->addr;
        if (off % (line * 8) || off / line + out_h0 > t->h || out_w0 > t->w) continue;
        src = t.get();
        row0 = off / line;
    }
    if (!src && dont_swizzle && in_fmt <= 4 && (src = piece_target(in_paddr, in_w, std::max((in_dims >> 16) & ~7u, (out_h0 + 7) & ~7u), (s32)in_fmt)) &&
        out_w0 > in_w)
        src = nullptr;
    if (!src) return through_memory("no synced colour target of its width and format holds its rows");
    if (dont_swizzle) {
        static std::vector<u64> seen;  // which, the first few
        const u64 key = (u64)in_paddr << 32 | out_paddr;
        if (seen.size() < 8 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
            seen.push_back(key);
            LOG("[gl] transfer into a texture: %08x (%ux%u, from target %08x %ux%u row %u) -> %08x %ux%u, flags %08x (format %u -> %u, flip %u, scaling %u)\n",
                in_paddr, in_w, in_dims >> 16, src->addr, src->w, src->h, row0, out_paddr, out_w0, out_h0, flags, in_fmt, out_fmt, flip, scaling);
        }
        return transfer_to_target(*src, row0, out_paddr, out_w0, out_h0, out_fmt, flip, scaling, out_size);
    }
    const u32 hs = scaling != 0, vs = scaling == 2;
    const u32 out_w = out_w0 >> hs, out_h = out_h0 >> vs;
    {  // each kind of transfer to a screen, once: for the log
        static std::vector<u64> seen;
        const u64 key = (u64)in_paddr << 32 ^ out_paddr ^ (u64)out_dims << 16;
        if (seen.size() < 12 && std::find(seen.begin(), seen.end(), key) == seen.end()) {
            seen.push_back(key);
            LOG("[gl] transfer to a screen: %08x (%ux%u, target %08x %ux%u, row %u) -> %08x %ux%u, flags %08x\n", in_paddr, in_w, in_dims >> 16, src->addr,
                src->w, src->h, row0, out_paddr, out_w0, out_h0, flags);
        }
    }
    Display *d = nullptr;
    for (auto &x : displays)
        if (x.out_addr == out_paddr) d = &x;
    if (d && (d->out_w != out_w || d->out_h != out_h || d->s != res_scale)) {
        glDeleteTextures(1, &d->tex);
        d->tex = 0;
    }
    if (!d) {
        drop_displays(out_paddr, out_size, true);  // others it overlaps
        displays.emplace_back();
        d = &displays.back();
    }
    if (!d->tex) {
        glGenTextures(1, &d->tex);
        glBindTexture(GL_TEXTURE_2D, d->tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, out_w * res_scale, out_h * res_scale);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    d->s = res_scale;
    d->out_addr = out_paddr, d->out_size = out_size, d->vaddr = mem::paddr_to_vaddr(out_paddr);
    d->out_w = out_w, d->out_h = out_h, d->out_fmt = out_fmt, d->flip = flip;
    d->in_memory = false;
    d->wider = std::max(out_w, out_h) <= 340 ? bottom_done() : 1;
    d->hash = pptr(out_paddr) ? hash_bytes(pptr(out_paddr), out_size) : 0;
    src->fresh = true;
    // (enlarged by the copy itself, where the rows it takes start at a pixel of the smaller picture)
    if (src->q && ((src->h - row0 - out_h0) & 3 || (out_w0 | out_h0) & 3)) whole(*src);
    // the input's memory rows row0 .. row0 + out_h0 - 1 are GL rows h - row0 - out_h0 .. h - row0 - 1; linear filtering at exactly 2:1
    // averages pairs (and 2x2 blocks), as the transfer does
    if (!src_fbo) glGenFramebuffers(1, &src_fbo);
    if (!disp_fbo) glGenFramebuffers(1, &disp_fbo);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, src_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, src->tex, 0);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, disp_fbo);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, d->tex, 0);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    const GLint y0 = (GLint)(src->h - row0 - out_h0), S = (GLint)res_scale, q = (GLint)q_of(*src);
    glBlitFramebuffer(0, y0 * q / 4, out_w0 * q / 4, (y0 + out_h0) * q / 4, 0, 0, out_w * S, out_h * S, GL_COLOR_BUFFER_BIT,
                      hs || vs || src->q ? GL_LINEAR : GL_NEAREST);
    if (src->q) blit_edges(y0 * q / 4, out_w0 * q / 4, out_h0 * q / 4, out_w * S, out_h * S);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    if (f60_want.load(std::memory_order_relaxed)) f60_record_xfer(*src, row0, out_paddr, out_w0, out_h0, out_w, out_h, flip, hs || vs);
    deferred_count++;
    check_gl("a display transfer");
    return true;
}

// every 10 s, from gl_present (the GPU thread presents every frame; metal_flush only runs for what the CPU shades)
void report_stats() {
    if (g_frame < last_report_frame + 600) return;  // every 10 s
    {
        last_report_frame = g_frame;
        LOG("[gl] last 10 s: %llu batches, %llu draws, %llu triangles, %u write-backs, %u uploads, %u fills on the GPU; %zu shaders (%u failed), %zu textures, %zu targets\n",
            (unsigned long long)st_batches, (unsigned long long)st_draws, (unsigned long long)st_tris, writebacks, uploads, fills_on_gpu, pipes.size(), compile_fails,
            textures.size(), targets.size());
        extern double g_tex_hash_ms, g_tex_decode_ms;
        extern u64 g_tex_hash_bytes;
        extern u32 g_tex_decodes;
        if (wb_peeks)
            LOG("[gl] reads of a few bytes of a target: %u, %u of them read from the GPU, in %llu ms\n", wb_peeks, wb_peek_gpu,
                (unsigned long long)(wb_peek_ns / 1000000));
        wb_peek_gpu = 0, wb_peek_ns = 0;
        LOG("[gl] vertex programs on the GPU: %llu draws, %llu vertices; %llu draws left to the CPU; %zu vertex shaders\n",
            (unsigned long long)hw_draws, (unsigned long long)hw_verts, (unsigned long long)hw_fallbacks, vp_count);
        LOG("[gl] their vertices: %llu KB sent, %llu KB sent before by the same list\n", (unsigned long long)(hw_sent_bytes >> 10),
            (unsigned long long)(hw_same_bytes >> 10));
        hw_draws = hw_verts = hw_fallbacks = hw_sent_bytes = hw_same_bytes = 0;
        LOG("[gl] time in the last 10 s (ms): GL batches %llu (texture uploads %llu), presenting %llu (waiting in swap %llu); "
            "textures checked %.0f (%llu MB), decoded %.0f (%u)\n",
            (unsigned long long)(flush_ns / 1000000), (unsigned long long)(tex_upload_ns / 1000000), (unsigned long long)(present_ns / 1000000),
            (unsigned long long)(swap_ns / 1000000), g_tex_hash_ms, (unsigned long long)(g_tex_hash_bytes >> 20), g_tex_decode_ms, g_tex_decodes);
        LOG("[gl] targets brought from memory: %llu, %llu ms writing back first, %llu ms uploading; depth samples prepared %llu ms\n",
            (unsigned long long)sync_count, (unsigned long long)(sync_wb_ns / 1000000), (unsigned long long)(sync_up_ns / 1000000),
            (unsigned long long)(prep_depth_ns / 1000000));
        sync_count = sync_wb_ns = sync_up_ns = prep_depth_ns = 0;
        for (auto &t : targets) {  // which ones (the first lines of the log said it for the first few only, 2026-12-05)
            if (t->syncs >= 20)
                LOG("[gl]   from memory %u times: %s target %08x %ux%u format %u\n", t->syncs, t->depth ? "depth" : "colour", t->addr, t->w, t->h, t->fmt);
            t->syncs = 0;
        }
        LOG("[gl] GL time per draw: %.1f us (vertices and target %.1f, uniforms %.1f, pipeline, state and textures %.1f, the draw call %.1f)\n",
            st_draws ? flush_ns / 1000.0 / st_draws : 0.0, st_draws ? draw_part_ns[0] / 1000.0 / st_draws : 0.0,
            st_draws ? draw_part_ns[1] / 1000.0 / st_draws : 0.0, st_draws ? draw_part_ns[2] / 1000.0 / st_draws : 0.0,
            st_draws ? draw_part_ns[3] / 1000.0 / st_draws : 0.0);
        LOG("[gl] of that third part, per draw (us): the pipeline %.1f, the state %.1f, the textures %.1f\n", st_draws ? draw_sub_ns[0] / 1000.0 / st_draws : 0.0,
            st_draws ? draw_sub_ns[1] / 1000.0 / st_draws : 0.0, st_draws ? draw_sub_ns[2] / 1000.0 / st_draws : 0.0);
        extern u64 g_light_lut_new, g_light_lut_reused;
        LOG("[gl] lighting tables: %llu written by the game (%llu the same as one of the last 64), %llu made as textures (%llu rows) in %.1f ms, "
            "%.1f of it uploading\n",
            (unsigned long long)(g_light_lut_new + g_light_lut_reused), (unsigned long long)g_light_lut_reused, (unsigned long long)light_lut_uploads,
            (unsigned long long)light_lut_rows, light_lut_ns / 1e6, light_lut_up_ns / 1e6);
        light_lut_rows = light_lut_up_ns = 0;
        LOG("[gl] textures per draw (us): the three units %.1f, the tables %.1f\n", st_draws ? bind_units_ns / 1000.0 / st_draws : 0.0,
            st_draws ? bind_luts_ns / 1000.0 / st_draws : 0.0);
        LOG("[gl] uniform blocks: %llu sent, %llu the same as the last draw's (left bound)\n", (unsigned long long)ubo_sent,
            (unsigned long long)ubo_reused);
        ubo_sent = ubo_reused = 0;
        bind_units_ns = bind_luts_ns = 0;
        g_light_lut_new = g_light_lut_reused = light_lut_uploads = light_lut_ns = 0;
        draw_sub_ns[0] = draw_sub_ns[1] = draw_sub_ns[2] = 0;
        draw_part_ns[0] = draw_part_ns[1] = draw_part_ns[2] = draw_part_ns[3] = 0;
        flush_ns = tex_upload_ns = present_ns = swap_ns = 0;
        g_tex_hash_ms = g_tex_decode_ms = 0;
        g_tex_hash_bytes = 0;
        g_tex_decodes = 0;
        st_batches = st_draws = st_tris = 0;
        writebacks = uploads = fills_on_gpu = 0;
    }
    LOG("[gl] texture copies on the GPU: %u (%u in all of parts of a target); targets brought up to date from others over their memory, on the GPU: %u\n",
        gpu_copies, part_copies, alias_blits);
    LOG("[gl] on the GPU too: rows of a depth target from another %u; since the start, tiles copied inside a target %u, fills of some of a target's tiles %u\n", depth_row_blits,
        tile_copies, part_fills);
    gpu_copies = alias_blits = depth_row_blits = 0;
    if (dyn_on)
        LOG("[gl] dynamic resolution: %.2fx now of %ux; %u scenes drawn smaller, %u of them enlarged before what goes over them, %u depths enlarged\n",
            dyn_q / 4.0, res_scale, dyn_scenes, dyn_enlarged, dyn_depths);
    dyn_scenes = dyn_enlarged = dyn_depths = 0;
    LOG("[gl] render targets: sampled as textures %llu; write-backs for CPU reads %u (and %u reads of a few tiles), for partial CPU writes %u; targets the CPU wrote %u "
        "(definite) %u (cache flush), small targets at the end of a list %u\n", (unsigned long long)rtt_samples, wb_reads, wb_peeks, wb_prewrites, up_definite, up_maybe, wb_lists);
    rtt_samples = 0;
    wb_reads = wb_peeks = wb_prewrites = up_definite = up_maybe = wb_lists = 0;
    LOG("[gl] shaders: %u stages made (%u failed), %zu pipelines; at start %u of %u from the last sessions, in %llu ms\n", compiled, compile_fails,
        pipes.size(), start_done, start_listed, (unsigned long long)start_ms);
}

// A new internal resolution (the menu, or docking): what the GPU holds goes to memory at the old one, and every target and screen image
// is made again at the new one from there
void rescale(u32 s) {
    state_valid = pipe_valid = false;
    write_back_overlapping(0, 0xffffffffu);
    for (auto &d : displays) materialize(d);  // the screens in memory meanwhile: shown from there until the next transfer
    for (auto &kv : fbos) glDeleteFramebuffers(1, &kv.second);
    fbos.clear();
    for (auto &t : targets) {
        glDeleteTextures(1, &t->tex);
        if (t->alt_tex) glDeleteTextures(1, &t->alt_tex);
        if (t->pad_tex) glDeleteTextures(1, &t->pad_tex);
        if (t->dcol_tex) glDeleteTextures(1, &t->dcol_tex);
    }
    targets.clear();
    for (auto &d : displays) glDeleteTextures(1, &d.tex);
    displays.clear();
    f60_drop_twins();  // (and the 60 fps option's frames: their targets are gone)
    LOG("[gl] internal resolution %ux -> %ux (%s)\n", res_scale, s, appletGetOperationMode() == AppletOperationMode_Console ? "docked" : "handheld");
    res_scale = s;
}

// Whether the GPU keeps up, for the menu, after each swap. Windows of 3 s: one is slow when 40% of it or more went waiting in the swap
// and fewer than 92 of 100 VBlanks got a frame (the slow zones' log: 65% and 50 to 67 of 100; the faster ones: 14% at most; a game
// that holds its own 30 doesn't wait in the swap), and calm under 15%. Not with vsync = 1 (the swap waits for the display then), nor
// while the menu is open (2026-12-08).
std::atomic<u32> limit_pct{0}, limit_scale{0}, limit_shown{0};  // the verdict: % of the time waiting in the swap (0: not the limit), at which scale, frames per 100 VBlanks
bool gl_gpu_limited(u32 *pct, u32 *per100) {
    if (!limit_pct.load() || limit_scale.load() != res_scale) return false;
    *pct = limit_pct.load(), *per100 = limit_shown.load();
    return true;
}
// The CPU's verdict beside the GPU's (2026-12-08): 1 the game's own code is the limit, 2 our GPU (render) thread is, 0 neither.
// *busy: that thread's % of the window, *per100: the game's frames per 100 VBlanks. Not tied to the scale: neither thread's work is
// the GPU's pixels.
std::atomic<u32> cpu_limit_kind{0}, cpu_limit_busy{0}, cpu_limit_shown{0};
int gl_cpu_limited(u32 *busy, u32 *per100) {
    const u32 k = cpu_limit_kind.load();
    if (k) *busy = cpu_limit_busy.load(), *per100 = cpu_limit_shown.load();
    return (int)k;
}
// Windows of 3 s since the game started, for the menu's recommended clocks (frontend_switch.cpp, kept per game across sessions): all
// of them handheld and docked, the GPU's slow ones handheld and docked, and the ones where the game's own code or our GPU thread was
// the limit (the verdicts' rules below, a window each, without the two in a row)
std::atomic<u32> limit_windows[6];
void gl_limit_windows(u32 out[6]) {
    for (int i = 0; i < 6; i++) out[i] = limit_windows[i].load();
}
void pace_step(u64 swap_dt) {
    static u64 t0, frame0, waited;
    static u32 shown, swaps0[2], made0;
    const u64 now = now_ns();
    const bool docked = appletGetOperationMode() == AppletOperationMode_Console;
    if (switch_vsync() || menu_is_open || !t0) {  // (the verdict below stays as it was while the menu is open: the menu shows it)
        t0 = now, frame0 = g_frame, waited = 0, shown = 0;
        u32 a, b;
        switch_busy_window(&a, &b);  // (the busy times start over with the window)
        swaps0[0] = kernel::gsp_swaps(0), swaps0[1] = kernel::gsp_swaps(1), made0 = stages_made.load();
        return;
    }
    waited += swap_dt, shown++;
    if (now - t0 < 3000000000ull) return;
    const u64 wall = now - t0, vblanks = g_frame - frame0;
    const bool slow = waited * 100 >= wall * 40 && (u64)shown * 100 < vblanks * 92;
    const bool calm = waited * 100 < wall * 15;
    const u32 pct = (u32)(waited * 100 / wall), n = shown;
    t0 = now, frame0 = g_frame, waited = 0, shown = 0;
    // the same window's CPU side: how busy each thread was (the watchdog's measures), the game's own frames (a screen's buffer
    // changes, the busier screen's), and whether a shader was made in it
    u32 render_pct = 0, guest_pct = 0;
    switch_busy_window(&render_pct, &guest_pct);
    const u32 sw[2] = {kernel::gsp_swaps(0), kernel::gsp_swaps(1)}, made = stages_made.load();
    const u32 frames = std::max(sw[0] - swaps0[0], sw[1] - swaps0[1]);
    const bool compiling = made != made0;
    swaps0[0] = sw[0], swaps0[1] = sw[1], made0 = made;
    // The verdict the menu shows beside the resolution (gl_gpu_limited): the GPU is the limit after two slow windows in a row (6 s of
    // the measure above, not a guess from the game or the scale), and no longer after three that aren't; it holds for the scale it
    // was measured at. The user asked for a warning there and no change of resolution behind their back (2026-12-08).
    {
        static u32 slow_run, ok_run;
        if (slow) {
            ok_run = 0;
            if (++slow_run >= 2) {
                if (!limit_pct.load())
                    LOG("[gl] the GPU is the limit here at %ux: %u%% of the last 3 s waiting in the swap, %u frames in %llu VBlanks (the menu says so)\n",
                        res_scale, pct, n, (unsigned long long)vblanks);
                limit_pct = pct ? pct : 1, limit_scale = res_scale, limit_shown = vblanks ? (u32)((u64)n * 100 / vblanks) : 0;
            }
        } else {
            slow_run = 0;
            if (++ok_run >= 3 && limit_pct.exchange(0)) LOG("[gl] the GPU keeps the game's pace again\n");
        }
    }
    // The CPU's verdict (gl_cpu_limited; 2026-12-08), by the same rule of two windows in a row to set and three to clear. A window
    // counts when all of these hold:
    // - the game is under a pace of its own. Nothing here knows the pace a game asks for (it waits for VBlanks itself, one, two or
    //   three a frame), so a window is "on a pace" when its frames are 92 to 104 of 100 of the VBlanks, of half of them or of a third
    //   (60, 30 or 20 a second; 92 is the GPU rule's, 104 allows a frame counted across the window's edge), and under one otherwise.
    //   A game that holds its own 30 is on a pace and never counts, however busy. The other way round a 60 game that falls to a
    //   steady 30 is not seen: it waits for every second VBlank and its thread is then not saturated either, so nothing false is
    //   said, the case is only missed. Under 15 of 100 (9 a second) is taken for a loading screen, where the game's thread is busy
    //   reading files and no advice applies. The bands and the 15 are design values, not yet measured on the console.
    // - the swap's wait is small (`calm`, under 15%: the faster zones' log had 14% at most), so the GPU is not what is waited for.
    // - one thread is saturated, 90% or more of the window (design value, not yet measured on the console; the measures are the
    //   watchdog line's: the GPU thread's time in the game's command lists, and the samples, 234 a second, at which a guest thread
    //   had the CPU, the guest's threads taking turns on one core). The GPU thread first: with it saturated the game's thread may be
    //   counted busy while it waits for a list to end, and a game that is the limit itself leaves the GPU thread waiting for lists.
    //   Its swap wait is outside its busy time, so 90% busy leaves 10% at most for the swap. Not told apart, and not yet measured:
    //   time the GPU thread waits for the GPU inside a list (a target read back for the game), which counts as the thread's own.
    //   A window in which a shader was made is not the GPU thread's verdict: that is the compile, and it passes.
    {
        static u32 cpu_run, cpu_ok, cpu_kind;
        auto paced = [&](u64 k) { return frames * k * 100 >= vblanks * 92 && frames * k * 100 <= vblanks * 104; };
        const bool under = vblanks && !paced(1) && !paced(2) && !paced(3) && (u64)frames * 100 >= vblanks * 15;
        const u32 kind = !under || !calm ? 0 : render_pct >= 90 ? (compiling ? 0 : 2) : guest_pct >= 90 ? 1 : 0;
        limit_windows[docked]++;
        if (slow) limit_windows[2 + docked]++;
        if (kind) limit_windows[3 + kind]++;
        if (kind) {
            cpu_ok = 0;
            cpu_run = kind == cpu_kind ? cpu_run + 1 : 1, cpu_kind = kind;
            if (cpu_run >= 2) {
                if (cpu_limit_kind.load() != kind)
                    LOG("[gl] the CPU is the limit here, %s: busy %u%% of the last 3 s (GPU thread %u%%, guest threads %u%%), %u game frames in "
                        "%llu VBlanks, %u%% of the time waiting in the swap (the menu says so)\n",
                        kind == 1 ? "the game's own code" : "our GPU thread", kind == 1 ? guest_pct : render_pct, render_pct, guest_pct, frames,
                        (unsigned long long)vblanks, pct);
                cpu_limit_busy = kind == 1 ? guest_pct : render_pct, cpu_limit_shown = (u32)((u64)frames * 100 / vblanks);
                cpu_limit_kind = kind;
            }
        } else {
            cpu_run = 0, cpu_kind = 0;
            if (++cpu_ok >= 3 && cpu_limit_kind.exchange(0)) LOG("[gl] the CPU keeps the game's pace again\n");
        }
    }
}

// The dynamic resolution's scale, after each swap. It goes down where the GPU was busy 94% of the time or more: what a game waits for then,
// whatever its pace. It goes up again once the next quarter is expected to fit in 86%, for two seconds on end, and as many quarters at once as
// fit in 70% (a moment's load left the picture coming back for twelve seconds, the GPU at 9%: measured, 2026-12-22); a step up
// taken back soon after doubles that wait (to a minute at most), so that the picture doesn't come and go. What a scale costs is learned
// from the changes themselves: only a part of the GPU's time follows the scene's pixels (the other screen, what goes over the scene and
// the vertices don't), and counting all of it kept the scene small with room to spare (measured, 2026-12-22: 18% less time at half).
// Only deko3d's renderer says the GPU's time. With the others the wait in the swap stands for it (pace_step), which says that the GPU is
// late but not how much room it has: a step up there is a try, after a longer wait.
#ifdef DKGL
extern "C" unsigned long long dkgl_gpu_time(void);  // (dkgl.cpp) ns the GPU has worked since the start, of the lists it is done with
extern "C" unsigned long long dkgl_shown_time(void);  // (of them, drawing the screens on the display: between dkgl_mark(0) and (1))
extern "C" unsigned long long dkgl_over_time(void);   // (and what is drawn after them: the menu)
extern "C" void dkgl_mark(int end);
extern "C" int dkgl_dyn_test;                       // (dkgl.txt: dyn_test) see dyn_step
#endif
std::atomic<u32> dyn_shown_q{0};  // for the menu's thread: what the scenes are drawn at now, in quarters; 0: at the resolution chosen
u32 gl_dynamic_quarters() { return dyn_shown_q.load(std::memory_order_relaxed); }
void gl_set_dynamic_res(int mode) { dyn_mode = std::clamp(mode, 0, 2); }
void dyn_step(u64 swap_dt) {
    static u64 t0, gpu0, frame0, waited, calm_since, raised_at, hold;
    static u32 shown, scale0, settle;
    static double part, frame_before;  // the part of a frame's GPU time at the full scale that follows the scene's pixels; a frame's time before a change
    static u32 q_before;
    const u32 full = full_q(), least = std::max(4u, dyn_mode == 2 ? (full + 1) / 2 : (full * 3 + 3) / 4);
    // (not with the frames in between: those draw a frame again with the targets as they were)
    const bool on = dyn_mode && least < full && !f60_want.load(std::memory_order_relaxed);
    if (!on && !dyn_on) return;
    const u64 now = now_ns();
    if (on != dyn_on || scale0 != res_scale) {
        if (!on)
            for (auto &t : targets) whole(*t);
        if (on != dyn_on) LOG("[gl] dynamic resolution: %s\n", on ? "on" : "off");
        dyn_on = on, scale0 = res_scale, dyn_q = full, t0 = 0, calm_since = now, raised_at = 0, hold = 0;
        part = 0.6, q_before = 0;
        dyn_shown_q = 0;
        if (!on) return;
    }
    dyn_q = std::clamp(dyn_q, least, full);
#ifdef DKGL
    const u64 gpu = dkgl_gpu_time();
    const int test = dkgl_dyn_test;
#else
    const u64 gpu = 0;
    static const int test = getenv("DYN_TEST") ? atoi(getenv("DYN_TEST")) : 0;  // (the PC's bench)
#endif
    if (test < 0) {  // (a test) every scale in turn, down and up, one every -test frames
        static u32 n, at;
        if (++n >= (u32)-test) {
            n = 0, at = (at + 1) % (2 * (full - least));
            dyn_q = full - (at <= full - least ? at : 2 * (full - least) - at);
            dyn_shown_q = dyn_q == full ? 0 : dyn_q;
        }
        return;
    }
    if (menu_is_open || !t0) {
        t0 = now, gpu0 = gpu, frame0 = g_frame, waited = 0, shown = 0, settle = 1;
        return;
    }
    waited += swap_dt, shown++;
    const u64 wall = now - t0, busy = (gpu - gpu0) * (test > 0 ? (u64)test : 100) / 100;  // (test > 0: as if the GPU took test% of its time)
    static bool timed;  // (the renderer says the GPU's time)
    timed |= gpu != 0;
    if (wall < (timed ? 130000000ull : 1000000000ull)) return;
    const u64 vblanks = g_frame - frame0;
    const u32 frames = shown;
    const u64 wait = waited;
    t0 = now, gpu0 = gpu, frame0 = g_frame, waited = 0, shown = 0;
    if (settle) {  // (the frames under way when the scale changed)
        settle--;
        return;
    }
    if (wall > 1000000000ull * 3) return;  // (something stopped the game: a file, a shader)
    bool down, room;
    u32 steps = 1;
    if (timed) {
        const double frame = frames ? (double)busy / frames : 0;
        auto pixels = [&](u32 q) { return (double)(q * q) / (full * full); };
        if (q_before && frame > 0 && frame_before > 0) {  // (the first reading after a change: what the change gave)
            const double k = frame / frame_before, d = 1 - pixels(dyn_q) - k * (1 - pixels(q_before));
            if (d != 0) part += (std::clamp((1 - k) / d, 0.1, 1.0) - part) * 0.4;
        }
        q_before = 0;
        auto cost = [&](u32 q) { return 1 - part + part * pixels(q); };
        down = busy * 100 >= wall * 94;
        room = busy * cost(dyn_q + 1) < wall * 0.86 * cost(dyn_q);
        if (room)
            while (dyn_q + steps < full && busy * cost(dyn_q + steps + 1) < wall * 0.7 * cost(dyn_q)) steps++;
        // late already: as many steps as a frame in every VBlank asks for, three at most
        if (down)
            while (steps < 3 && dyn_q > least + steps && frame * cost(dyn_q - steps) > 0.9e9 / 60 * cost(dyn_q)) steps++;
        frame_before = frame;
    } else {
        if (switch_vsync()) return;
        down = wait * 100 >= wall * 40 && (u64)frames * 100 < vblanks * 92;
        room = wait * 100 < wall * 15;
    }
    const u64 base = timed ? 2 : 20, most = timed ? 60 : 300;
    hold = std::max(hold, base);
    static u32 told;
    if (down || !room) calm_since = now;
    if (raised_at && now - raised_at > 10000000000ull) raised_at = 0, hold = base;  // (the step up lasted)
    if (down && dyn_q > least) {
        if (raised_at) hold = std::min(hold * 2, most), raised_at = 0;
        const u32 was = q_before = dyn_q;
        dyn_q = std::max(least, dyn_q - std::min(steps, dyn_q));
        settle = 1;
        if (told++ < 60)
            LOG("[gl] dynamic resolution: %.2fx -> %.2fx, the GPU was busy %u%% of the time (%u frames in %llu VBlanks)\n", was / 4.0, dyn_q / 4.0,
                (unsigned)(busy * 100 / wall), frames, (unsigned long long)vblanks);
    } else if (room && dyn_q < full && now - calm_since >= hold * 1000000000ull) {
        const u32 was = q_before = dyn_q;
        dyn_q = std::min(full, dyn_q + steps);
        raised_at = calm_since = now, settle = 1;
        if (told++ < 60)
            LOG("[gl] dynamic resolution: %.2fx -> %.2fx, the GPU busy %u%% of the time, %u%% of it by the scene's size\n", was / 4.0, dyn_q / 4.0,
                (unsigned)(busy * 100 / wall), (unsigned)(part * 100));
    }
    dyn_shown_q = dyn_q == full ? 0 : dyn_q;
}

// The screens into the window, from the frontend's GPU thread. rects: which screen (0 top, 1 bottom) and where it goes, in a 1280x720
// window with y down, its opacity and its quarter turns clockwise; a layout may leave a screen out or show one more than once, drawn
// in order. cpu_pixels converts a screen guest
// memory holds, for an LCD buffer no display image is for.
// (any thread) the screens enlarged by FSR 1: 0 off, 1 on, 2 on and sharper
void gl_set_fsr(int mode) { fsr_mode = mode; }
// (any thread) a filter's text (port/filters), which the screens are drawn through in FSR's place; "" none. The program compiles it at the next
// picture; gl_filter_refused: it couldn't
static std::mutex filter_m;
static std::string filter_wanted;
static std::atomic<unsigned> filter_serial{0};
static std::atomic<bool> filter_bad{false};
void gl_set_filter(const std::string &text) {
    std::lock_guard<std::mutex> lk(filter_m);
    if (text != filter_wanted) filter_wanted = text, filter_bad = false, filter_serial++;
}
bool gl_filter_refused() { return filter_bad; }
// (any thread) the lines of the picture sent to a television: 0 the television's own, or 720, 1080, 1440, 2160
void gl_set_output(int lines) { output_lines = lines; }
int gl_output_lines() { return win_h; }
// (the GPU thread, before gl_present) what of the overlay isn't clear: x0, y0, x1, y1
// (the GPU thread, before gl_present) what the layout has around the screens: 1280x720, copied again when its number is another; null: nothing.
// front: over the screens, which are seen through its holes
static const unsigned *picture_px;
static unsigned picture_serial;
static bool picture_front;
void gl_set_picture(const unsigned *px, unsigned serial, bool front) { picture_px = px, picture_serial = serial, picture_front = front; }
void gl_overlay_bounds(int x0, int y0, int x1, int y1) { overlay_at[0] = x0, overlay_at[1] = y0, overlay_at[2] = x1, overlay_at[3] = y1; }

// While the menu is open, once a second: what the screens' drawing with their filter takes the GPU, and what all of it does, in us of each
// 1/60 s (a game at 30 pictures a second has twice that for each). 0: not measured yet, or another renderer, which doesn't say its times
std::atomic<u32> cost_shown_us{0}, cost_all_us{0};
void gl_measured(u32 *shown_us, u32 *all_us) { *shown_us = cost_shown_us, *all_us = cost_all_us; }
void cost_step() {
#ifdef DKGL
    static u64 began, game0, shown0;
    static unsigned serial;
    static bool on;
    const u64 now = now_ns();
    if (!menu_is_open || serial != filter_serial.load()) {
        if (cost_all_us) cost_shown_us = cost_all_us = 0;
        serial = filter_serial.load(), began = now + 400000000, on = false;  // (not the pictures that were under way)
        return;
    }
    if (now < began || (on && now - began < 1000000000)) return;
    const u64 game = dkgl_gpu_time() - dkgl_over_time(), shown = dkgl_shown_time(), wall = now - began;  // (without the menu, which isn't there in play)
    if (on) cost_shown_us = (u32)((shown - shown0) * 16667 / wall), cost_all_us = (u32)((game - game0) * 16667 / wall);
    began = now, game0 = game, shown0 = shown, on = true;
#endif
}
void gl_present(const kernel::FramebufferInfo *fb, const int (*rects)[7], int nrects, const int *widths,
                void (*cpu_pixels)(const kernel::FramebufferInfo &, int, u32 *), const int *cross, const u32 *overlay, u32 overlay_version) {
    state_valid = pipe_valid = false;
    if (!active || !ensure_gl()) return;
    if (const u32 w = target_scale(); w != res_scale) rescale(w);
    {
        trace::Timer t(trace::STEP, trace::S_TRIM);
        trim_textures();
    }
    {
        trace::Timer t(trace::STEP, trace::S_SIZE);
        output_step();
    }
    const u64 present_t0 = now_ns();
    if (frame_log == 2) {
        // Not ended by the first image shown: one came with no draw before it (the screens are shown at VBlank too, and each screen is an
        // image of its own), and the log asked for held "0 draws" twice (console, 2026-12-05). Three images shown after the first draw.
        frame_log_shown++;
        if (frame_log_n) frame_log_after++;
        if (frame_log_after >= 3 || frame_log_n >= 1500 || frame_log_shown >= 600) {
            LOG("[frame] the log ends: %u draws, %u images shown\n", frame_log_n, frame_log_shown);
            frame_log = 0;
        } else if (frame_log_n) {
            LOG("[frame] an image is shown (after draw %u)\n", frame_log_n);
        }
    } else if (frame_log == 1 && !menu_is_open) {
        frame_log = 2, frame_log_n = frame_log_shown = frame_log_after = 0;
        LOG("[frame] the next draws, asked for from the menu\n");
    }
    if (!prog_gpu) {
        prog_gpu = link(shader_text::present_vs_turn, present_fs_gpu);
        prog_cpu = link(shader_text::present_vs_turn, present_fs_cpu);
        glGenVertexArrays(1, &present_vao);
        glGenTextures(2, cpu_tex);
        for (int i = 0; i < 2; i++) {
            glBindTexture(GL_TEXTURE_2D, cpu_tex[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 400, 240);
        }
        glGenSamplers(1, &smooth_sampler);
        glSamplerParameteri(smooth_sampler, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glSamplerParameteri(smooth_sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(smooth_sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glSamplerParameteri(smooth_sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glViewport(0, 0, win_w, win_h);
    glClearColor(0, 0, 0, 1);
    // Black where no screen goes, and only there: at a television's size the whole window cleared, to be drawn over nearly whole after,
    // was memory written twice at every picture.
    struct Area {
        int x0, y0, x1, y1;  // (y down)
    };
    std::vector<Area> bare{{0, 0, win_w, win_h}}, next;
    for (int i = 0; i < nrects; i++) {
        const int s = rects[i][0] ? 1 : 0, *lr = rects[i] + 1;
        if (!fb[s].valid || !fb[s].addr_left || lr[4] < 100) continue;
        const Area r{std::max(win_x(lr[0]), 0), std::max(win_y(lr[1]), 0), std::min(win_x(lr[0] + lr[2]), win_w), std::min(win_y(lr[1] + lr[3]), win_h)};
        if (r.x0 >= r.x1 || r.y0 >= r.y1) continue;
        next.clear();
        for (const Area &a : bare) {  // what is left of it round the screen: above, below, and at its sides
            const int y0 = std::clamp(r.y0, a.y0, a.y1), y1 = std::clamp(r.y1, a.y0, a.y1);
            const Area parts[4] = {{a.x0, a.y0, a.x1, y0}, {a.x0, y1, a.x1, a.y1}, {a.x0, y0, std::min(r.x0, a.x1), y1}, {std::max(r.x1, a.x0), y0, a.x1, y1}};
            for (const Area &p : parts)
                if (p.x0 < p.x1 && p.y0 < p.y1) next.push_back(p);
        }
        bare.swap(next);
    }
    glEnable(GL_SCISSOR_TEST);
    for (const Area &a : bare) glScissor(a.x0, win_h - a.y1, a.x1 - a.x0, a.y1 - a.y0), glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    glBindVertexArray(present_vao);
    glActiveTexture(GL_TEXTURE0);
    // a 1280x720 picture over what is drawn, by its opacity: the layout's, the menu
    static GLuint ov_prog;
    if (!ov_prog && (overlay || picture_px)) ov_prog = link(present_vs, shader_text::overlay_fs);
    auto whole_picture = [&](GLuint &tex, u32 &seen, const u32 *px, u32 version, const int (&at)[4]) {
        glActiveTexture(GL_TEXTURE0);
        if (!tex) {
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1280, 720);
        }
        glBindTexture(GL_TEXTURE_2D, tex);
        if (seen != version) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1280, 720, GL_RGBA, GL_UNSIGNED_BYTE, px), seen = version;
        glBindSampler(0, 0);
        glViewport(0, 0, win_w, win_h);
        glEnable(GL_SCISSOR_TEST);
        window_scissor(at[0], at[1], at[2] - at[0], at[3] - at[1]);
        glEnable(GL_BLEND);
        glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        glBlendEquation(GL_FUNC_ADD);
        glUseProgram(ov_prog);
        glBindVertexArray(present_vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDisable(GL_BLEND);
        glDisable(GL_SCISSOR_TEST);
    };
    static GLuint back_tex;
    static u32 back_seen = ~0u;
    static const int k_whole[4] = {0, 0, 1280, 720};
    if (picture_px && !picture_front) whole_picture(back_tex, back_seen, picture_px, picture_serial, k_whole);
    // one screen's picture bound as the texture, and where its pixels are in it: present_uniforms' numbers (scale 0: one the CPU made)
    struct Picture {
        GLint out_w, out_h, flip, width, scale, pixel0, line0;
    };
    auto bind_screen = [&](int s) -> Picture {
        u32 line0, pixel0;
        Display *d = display_at(fb[s].addr_left, &line0, &pixel0);
        if (d && (line0 || pixel0)) {  // each such place once, for the log
            static std::vector<u64> told;
            const u64 key = (u64)fb[s].addr_left << 32 | d->vaddr;
            if (told.size() < 12 && std::find(told.begin(), told.end(), key) == told.end()) {
                told.push_back(key);
                LOG("[gl] screen %d shows from %08x, line %u pixel %u of the %ux%u image at %08x\n", s, fb[s].addr_left, line0, pixel0, d->out_w, d->out_h,
                    d->vaddr);
            }
        }
        glBindSampler(0, 0);
        if (s == 0 && f60_show >= 0) {  // (the 60 fps option: a picture of ours on the top screen, once, in place of the game's)
            const F60Pic &p = f60_pics[f60_show];
            glBindTexture(GL_TEXTURE_2D, p.tex);
            return {(GLint)p.out_w, (GLint)p.out_h, p.flip ? 1 : 0, widths[s], (GLint)p.scale, (GLint)p.pixel0, (GLint)p.line0};
        }
        if (d && !d->in_memory) {
            glBindTexture(GL_TEXTURE_2D, d->tex);
            return {(GLint)d->out_w, (GLint)d->out_h, d->flip ? 1 : 0, widths[s], (GLint)d->s, (GLint)pixel0, (GLint)line0};
        }
        static std::vector<u32> px;
        px.resize(400 * 240);
        cpu_pixels(fb[s], widths[s], px.data());
        glBindTexture(GL_TEXTURE_2D, cpu_tex[s]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, widths[s], 240, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        return {widths[s], 240, 0, widths[s], 0, 0, 0};
    };
    // one screen into the viewport that is set
    auto draw_screen = [&](int s) {
        const Picture p = bind_screen(s);
        glBindSampler(0, smooth_sampler);
        glUseProgram(p.scale ? prog_gpu : prog_cpu);
        if (p.scale) present_uniforms(p.out_w, p.out_h, p.flip, p.width, p.scale, p.pixel0, p.line0);
        else present_uniforms(p.out_w, p.out_h, 0, 0, 1);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindSampler(0, 0);
    };
    // FSR 1 (the option; shader_text.h): the screen enlarged to w x h. Full (1, 2): upright, into a picture of our own, left bound as the
    // texture for the sharpening that places it. Light (3): one pass, which places it too. False where the screen isn't enlarged (the
    // game is drawn at the window's size or over it).
    // A filter: the screen upright, as large as the GPU drew it (whole) and at the 3DS's own size (small, and the picture before's), and
    // the filter's program places it. Each screen's once a picture, however often the layout has it
    static struct {
        GLuint fbo, prog, whole[2], small[2][2];
        int w[2], h[2];
        bool flip[2];
        unsigned serial, tries, pictures;
        u64 again;
    } ft;
    if (const unsigned now = filter_serial.load(); now != ft.serial || (!ft.prog && ft.again && now_ns() > ft.again)) {
        if (now != ft.serial) ft.tries = 0;
        ft.serial = now, ft.again = 0;
        if (ft.prog) glDeleteProgram(ft.prog), ft.prog = 0;
        std::string text;
        {
            std::lock_guard<std::mutex> lk(filter_m);
            text = filter_wanted;
        }
        if (!text.empty()) {
            const u64 t0 = now_ns();
            ft.prog = link(shader_text::present_vs_turn, shader_text::filter_fs(text).c_str());
            GLint ok = 0;
            glGetProgramiv(ft.prog, GL_LINK_STATUS, &ok);
            if (ok) LOG("[filter] ready in %u ms\n", (unsigned)((now_ns() - t0) / 1000000));
            else {
                glDeleteProgram(ft.prog), ft.prog = 0;
#ifdef DKGL  // (one of the player's own: the console's compile thread has it now, and it is asked for again)
                if (ft.tries++ < 40) ft.again = now_ns() + 500000000ull;
                else
#endif
                    filter_bad = true, LOG("[filter] it isn't one that compiles\n");
            }
        }
    }
    bool filter_done[2] = {};
    auto filter_inputs = [&](int s) -> bool {
        const int w = widths[s];
        const int k = std::clamp((int)bind_screen(s).scale, 1, std::max(1, (win_h + 239) / 240));
        if (!ft.fbo) glGenFramebuffers(1, &ft.fbo);
        const auto into = [&](GLuint tex, int tw, int th) {
            glBindFramebuffer(GL_FRAMEBUFFER, ft.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            glViewport(0, 0, tw, th);
        };
        if (!ft.whole[s] || ft.w[s] != w * k || ft.h[s] != 240 * k) {
            if (ft.whole[s]) glDeleteTextures(1, &ft.whole[s]), glDeleteTextures(2, ft.small[s]);
            ft.w[s] = w * k, ft.h[s] = 240 * k;
            glGenTextures(1, &ft.whole[s]), glGenTextures(2, ft.small[s]);
            for (int i = 0; i < 3; i++) {
                glBindTexture(GL_TEXTURE_2D, i ? ft.small[s][i - 1] : ft.whole[s]);
                glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, i ? w : w * k, i ? 240 : 240 * k);
            }
            for (int i = 0; i < 2; i++) into(ft.small[s][i], w, 240), draw_screen(s);
        }
        into(ft.whole[s], ft.w[s], ft.h[s]), draw_screen(s);
        ft.flip[s] ^= 1;
        into(ft.small[s][ft.flip[s]], w, 240), draw_screen(s);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return filter_done[s] = true;
    };
    ft.pictures++;
    const int fsr = ft.prog ? 0 : fsr_mode.load(std::memory_order_relaxed);  // (a filter has its place)
    auto fsr_source = [&](int s, int w, int h, FsrBlock &v) -> bool {  // the screen bound, and where it is in its image
        const Picture p = bind_screen(s);
        const int scale = std::max(p.scale, 1);
        if (w > win_w || h > win_h || (w <= widths[s] * scale && h <= 240 * scale)) return false;
        if (!prog_easu) {
            prog_easu = link(present_vs, shader_text::fsr_easu_fs);
            prog_rcas = link(shader_text::present_vs_turn, shader_text::fsr_rcas_fs);
            prog_fsr_light = link(shader_text::present_vs_turn, shader_text::fsr_light_fs);
            LOG("[gl] FSR 1: screens enlarged with it from now on (mode %d)\n", fsr);
        }
        glBindSampler(0, smooth_sampler);
        if (p.scale) {  // the 3DS's image, on its side: the screen's width goes along its rows, the height down its pixels
            const float S = (float)p.scale, W = (float)p.width * S;
            v.at[0] = (float)(p.pixel0 + 240) * S, v.at[1] = (float)(p.flip ? p.line0 : p.out_h - p.line0) * S;
            v.at[2] = 1 / ((float)p.out_w * S), v.at[3] = 1 / ((float)p.out_h * S);
            v.way[1] = p.flip ? W : -W, v.way[2] = -240 * S;
        } else {  // a picture the CPU made, upright
            v.at[2] = 1 / 400.0f, v.at[3] = 1 / 240.0f;  // (cpu_tex's size)
            v.way[0] = (float)p.out_w, v.way[3] = (float)p.out_h;
        }
        return true;
    };
    auto fsr_enlarge = [&](int s, int w, int h) -> bool {
        FsrBlock v;
        if (fsr_tex && (fsr_tex_w != win_w || fsr_tex_h != win_h)) glDeleteFramebuffers(1, &fsr_fbo), glDeleteTextures(1, &fsr_tex), fsr_tex = 0;
        if (!fsr_tex) {
            fsr_tex_w = win_w, fsr_tex_h = win_h;
            glGenTextures(1, &fsr_tex);
            glBindTexture(GL_TEXTURE_2D, fsr_tex);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, win_w, win_h);
            glGenFramebuffers(1, &fsr_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fsr_fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fsr_tex, 0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
        }
        if (!fsr_source(s, w, h, v)) return false;
        glBindFramebuffer(GL_FRAMEBUFFER, fsr_fbo);
        glViewport(0, 0, w, h);
        glUseProgram(prog_easu);
        fsr_uniforms(v);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        return true;
    };
    // Screen sharing (share_switch.cpp): the screen the receiver asked for, at the 3DS's own size, read back for it to encode. Only when
    // one is connected and due a frame (30 a second at most): a pass of one or two triangles and a read of 77 to 192 thousand pixels.
    if (int shared; share::wants_frame(&shared)) {
        static GLuint cap_fbo, cap_tex;
        static std::vector<u8> cap;
        if (!cap_fbo) {
            glGenTextures(1, &cap_tex);
            glBindTexture(GL_TEXTURE_2D, cap_tex);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 400, 480);
            glGenFramebuffers(1, &cap_fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, cap_fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, cap_tex, 0);
        }
        const int cw = shared == 1 ? 320 : 400, ch = shared == 2 ? 480 : 240;
        glBindFramebuffer(GL_FRAMEBUFFER, cap_fbo);
        glViewport(0, 0, 400, 480);
        glClear(GL_COLOR_BUFFER_BIT);
        const bool have[2] = {fb[0].valid && fb[0].addr_left, fb[1].valid && fb[1].addr_left};
        // (the bottom one as the 3DS has it: what more there is at its sides is left out)
        const int bw = have[1] ? (int)(320 * gl_bottom_wider(fb[1].addr_left) + 0.5f) : 320;
        const auto bottom_at = [&](int x) {
            glEnable(GL_SCISSOR_TEST), glScissor(x, 0, 320, 240);
            glViewport(x - (bw - 320) / 2, 0, bw, 240), draw_screen(1);
            glDisable(GL_SCISSOR_TEST);
        };
        if (shared == 2) {  // the top screen above (GL's y goes up), the bottom one centred under it
            if (have[0]) glViewport(0, 240, 400, 240), draw_screen(0);
            if (have[1]) bottom_at(40);
        } else if (shared == 1) {
            if (have[1]) bottom_at(0);
        } else if (have[shared]) {
            glViewport(0, 0, cw, ch);
            draw_screen(shared);
        }
        cap.resize((size_t)cw * ch * 4);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, cw, ch, GL_RGBA, GL_UNSIGNED_BYTE, cap.data());
        share::submit_frame(cap.data(), cw, ch, shared);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        check_gl("a shared screen");
    }
#ifdef DKGL
    if (menu_is_open) dkgl_mark(0);
#endif
    for (int i = 0; i < nrects; i++) {
        const int s = rects[i][0] ? 1 : 0, *lr = rects[i] + 1;
        const int r[5] = {win_x(lr[0]), win_y(lr[1]), win_x(lr[0] + lr[2]) - win_x(lr[0]), win_y(lr[1] + lr[3]) - win_y(lr[1]), lr[4]};
        if (r[2] <= 0 || !fb[s].valid || !fb[s].addr_left) continue;
        const bool sideways = rects[i][6] & 1;
        const int up_w = sideways ? r[3] : r[2], up_h = sideways ? r[2] : r[3];  // (its size before its turn)
        FsrBlock light;
        if (ft.prog && !filter_done[s]) filter_inputs(s);
        const bool enlarged = fsr && (fsr == 3 ? fsr_source(s, up_w, up_h, light) : fsr_enlarge(s, up_w, up_h));
        glViewport(r[0], win_h - r[1] - r[3], r[2], r[3]);
        // (a screen less than opaque, from a layout of the user's: mixed with the screens drawn before it, by a constant)
        const bool mixed = r[4] < 100;
        if (mixed) {
            glEnable(GL_BLEND);
            glBlendColor(0, 0, 0, r[4] / 100.0f);
            glBlendFuncSeparate(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA, GL_ZERO, GL_ONE);
            glBlendEquation(GL_FUNC_ADD);
        }
        present_turn = rects[i][6] & 3;
        if (ft.prog) {
            const GLuint in[3] = {ft.whole[s], ft.small[s][ft.flip[s]], ft.small[s][!ft.flip[s]]};
            for (int k = 2; k >= 0; k--) glActiveTexture(GL_TEXTURE0 + k), glBindTexture(GL_TEXTURE_2D, in[k]), glBindSampler(k, smooth_sampler);
            light.at[0] = (float)widths[s], light.at[1] = 240, light.at[2] = (float)up_w / (float)widths[s], light.at[3] = (float)up_h / 240;
            light.q[3] = present_turn, light.r[0] = (float)(ft.h[s] / 240), light.r[1] = (float)ft.pictures;
            glUseProgram(ft.prog);
            fsr_uniforms(light);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            for (int k = 0; k < 3; k++) glBindSampler(k, 0);
        } else if (enlarged) {
            if (fsr == 3) {
                light.q[3] = present_turn, light.r[2] = 1.25f;
                glUseProgram(prog_fsr_light);
            } else {
                glBindTexture(GL_TEXTURE_2D, fsr_tex);
                light.q[3] = present_turn, light.r[0] = (float)up_w, light.r[1] = (float)up_h, light.r[2] = fsr == 2 ? 0.9f : 0.5f;
                glUseProgram(prog_rcas);
            }
            fsr_uniforms(light);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glBindSampler(0, 0);
        } else {
            draw_screen(s);
        }
        present_turn = 0;
        if (mixed) glDisable(GL_BLEND);
    }
#ifdef DKGL
    if (menu_is_open) dkgl_mark(1);
#endif
    if (picture_px && picture_front) whole_picture(back_tex, back_seen, picture_px, picture_serial, k_whole);
    if (cross) {  // the pointer: two small red bars
        glEnable(GL_SCISSOR_TEST);
        glClearColor(1.0f, 0.16f, 0.16f, 1);
        window_scissor(cross[0] - 6, cross[1] - 2, 13, 3);
        glClear(GL_COLOR_BUFFER_BIT);
        window_scissor(cross[0] - 1, cross[1] - 7, 3, 13);
        glClear(GL_COLOR_BUFFER_BIT);
        glDisable(GL_SCISSOR_TEST);
    }
    if (overlay) {  // the frontend's menu and frame rate, over everything: a 1280x720 picture, alpha blended
        static GLuint ov_tex;
        static u32 ov_uploaded = ~0u;
        whole_picture(ov_tex, ov_uploaded, overlay, overlay_version, overlay_at);  // (only where it has something: the frame rate is a corner)
    }
    f60_show = -1;
    if (!f60_want.load(std::memory_order_relaxed) && f60_last >= 0) f60_drop_twins();  // (turned off: its memory back)
    const u64 swap_t0 = now_ns();
    if (trace::on.load(std::memory_order_relaxed)) trace::add(trace::STEP, trace::S_DRAW, 0, trace::now() - (swap_t0 - present_t0), trace::now());
    {
        trace::Timer swap(trace::SWAP);
        eglSwapBuffers(egl_display, egl_surface);
    }
    const u64 swap_dt = now_ns() - swap_t0;
    swap_ns += swap_dt;
    pace_step(swap_dt);
    dyn_step(swap_dt);
    cost_step();
    // a state the uber shader stands in for gets its own, one a frame: the uber shader is far slower to draw with on this GPU (log,
    // 2026-11-21: 25% of the draws with it, 5 to 8 fps in a town and the title screen; 30 once the 40 waiting were compiled)
    {  // shader_wait: the method chosen in the menu since the last frame (the compile thread, if this is the first), and method 4's wait
        static int wait_seen = wait_method.load();
        const int wm = wait_method.load();
        if (wm != wait_seen) {
            wait_seen = wm;
            LOG("[gl] shader_wait = %d now (%s), from the menu\n", wm, wait_name(wm));
        }
        if (wm && !async_tried) async_start();
        wait_budget_ns = wm == 4 ? (u64)wait_ms.load() * 1000000 : 0;
    }
    if (!compile_pending()) preload_step();  // (one shader a frame at most, the game's own first)
    if (reset_wanted.exchange(false)) reset_caches();
    if (const int c = clamp_wanted.exchange(-1); c >= 0) {
#ifndef GL_DEPTH_CLAMP
#define GL_DEPTH_CLAMP 0x864F
#endif
        if (c) glEnable(GL_DEPTH_CLAMP);
        else glDisable(GL_DEPTH_CLAMP);
        LOG("[gl] depth like the 3DS (clamped, not clipped): %s\n", c ? "on" : "off");
    }
    present_ns += now_ns() - present_t0;
    report_stats();
    if (trace::on.load(std::memory_order_relaxed)) trace::add(trace::STEP, trace::S_AFTER, 0, trace::now() - (now_ns() - swap_t0 - swap_dt), trace::now());
    static u64 last_log;
    if (g_frame >= last_log + 600) {
        last_log = g_frame;
        LOG("[gl] display transfers on the GPU: %u, done in memory after all: %u, display images %zu; into textures on the GPU %u\n", deferred_count,
            materialized_count, displays.size(), tex_transfers);
        LOG("[gl] uber shader: %llu draws, %zu states waiting for their own shader; targets copied taller for sampling %llu, textures inside "
            "targets kept on the GPU %llu\n",
            (unsigned long long)uber_draws, fs_pending.size(), (unsigned long long)padded_copies, (unsigned long long)piece_targets);
        piece_targets = 0;
        {  // shader_wait: to tell the methods apart in a log
            u32 bg = sw_bg_made;
#ifdef DKGL
            static unsigned bg_seen;
            unsigned waiting = 0, made = 0;
            dkgl_compile_status(&waiting, &made);  // (dkgl.cpp's compile thread makes them)
            bg = made - bg_seen, bg_seen = made;
#endif
            LOG("[gl] shader wait: method %d (asked %d: %s); draws left out %llu, with a similar state's shader %llu, with their own after a wait "
                "%llu; stages made in the background %u, made or loaded on the GPU thread %u; the GPU thread making or waiting for shaders "
                "%llu ms in all, %llu ms the longest\n",
                wait_now(), wait_method.load(), wait_name(wait_method.load()), (unsigned long long)sw_skipped, (unsigned long long)sw_like,
                (unsigned long long)sw_waited, bg, sw_here_made, (unsigned long long)(sw_wait_ns / 1000000), (unsigned long long)(sw_wait_max / 1000000));
            sw_skipped = sw_like = sw_waited = 0;
            sw_bg_made = sw_here_made = 0;
            sw_wait_ns = sw_wait_max = 0;
        }
        LOG("[gl] fills also cleared in larger targets over them: %u; depth targets made colour for sampling %llu\n", bands_cleared,
            (unsigned long long)depth_colour_passes);
        LOG("[gl] textures deleted unused: %u; waiting for the GPU in the stream ring: %llu ms\n", tex_trimmed, (unsigned long long)(ring_wait_ns / 1000000));
        if (tex_part_uploads)
            LOG("[gl] textures the game changed in part: %llu uploads of the changed rows alone, %llu rows in all\n",
                (unsigned long long)tex_part_uploads, (unsigned long long)tex_part_rows);
        tex_part_uploads = tex_part_rows = 0;
        tex_trimmed = 0;
        ring_wait_ns = 0;
        depth_colour_passes = 0;
        padded_copies = 0;
        bands_cleared = 0;
        deferred_count = materialized_count = tex_transfers = 0;
        uber_draws = 0;
        {  // how many draws each form took
            char b[256];
            int n = 0;
            for (u32 i = 0; i < N_UBER; i++) {
                const UberForm &f = k_uber_forms[i];
                n += snprintf(b + n, sizeof b - n, " %s%u/%u%s %llu", f.lit ? "L" : "", f.stages, f.units, f.fog ? "f" : "", (unsigned long long)uber_form_draws[i]);
                uber_form_draws[i] = 0;
            }
            LOG("[gl] uber shader forms (stages/units, f: fog, L: lit), draws:%s\n", b);
        }
    }
}

void metal_guest_written(u32 paddr, u32 size, bool definite) {
    if (!active) return;
    for (auto &t : targets)
        if (overlaps(t->addr, t->bytes, paddr, size)) {
            // a possible write (a cache flush) counts only if the bytes changed
            if (definite || !t->synced || hash_bytes(pptr(t->addr), t->bytes) != t->hash) {
                if (t->synced) (definite ? up_definite : up_maybe)++;
                static u32 told;
                if (definite && t->synced && told < 24) {
                    told++;
                    LOG("[gl] the CPU wrote %08x+%x over %s target %08x %ux%u format %u\n", paddr, size, t->depth ? "depth" : "colour", t->addr, t->w,
                        t->h, t->fmt);
                }
                t->synced = false;
                t->gpu_newer = false;
            }
        }
    drop_displays(paddr, size, definite);  // the CPU wrote an LCD buffer: what it holds is the screen now
}
}  // namespace gpu
