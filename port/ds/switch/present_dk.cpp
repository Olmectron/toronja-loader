// The DS's screens put in the picture by the GPU, and its 3D drawn again larger (present_dk.h). deko3d's conventions: clip y +1
// is a picture's top row, clip z 0 to 1, a texture's first row is v 0. What deko3d 0.5.0 gets wrong (port/switch/banner_dk.cpp)
// isn't reached here: no index buffers, and the blends' alpha factors are the colour's own.
#include "present_dk.h"

#include <deko3d.h>

#include "../../switch/output_size.h"
#include "../../filters/filters.h"
#include "../draw3d.h"
#include "filter_text.h"
#include "quads.h"

#include <algorithm>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

// the build's compiled shaders (build_ds.py: uam, from shaders/*.glsl)
extern "C" {
extern const u8 ds_screen_vsh[], ds_screen_fsh[], ds_poly_vsh[], ds_poly_fsh[], ds_overlay_fsh[], ds_small_fsh[], ds_mix_a_fsh[], ds_mix_b_fsh[], ds_quick_fsh[];
extern const u32 ds_screen_vsh_size, ds_screen_fsh_size, ds_poly_vsh_size, ds_poly_fsh_size, ds_overlay_fsh_size, ds_small_fsh_size, ds_mix_a_fsh_size, ds_mix_b_fsh_size, ds_quick_fsh_size;
extern const struct DsFilter {
    unsigned long long hash;  // of its whole text (text_hash)
    const u8 *data;
    u32 size;
} ds_filters[];  // the filters the program has, compiled with the rest; the last has no data
// the compiler in the program itself (dkgl.cpp), for the player's own filters. Not in every build
__attribute__((weak)) int uam_compile_mem(int vertex, const char *glsl, void **data, unsigned *size);
}

namespace dsdk {
namespace {

constexpr u32 k_w = 1280, k_h = 720;  // the picture everything is laid out in; the window has the display's size (State::win_w)
constexpr u32 k_most_w = 256 + 2 * ds::k_around_x, k_most_h = 192 + 2 * ds::k_around_y;  // a screen with all that can be drawn past it
constexpr u32 k_scale = 4;  // the 3D picture at first: 1024x768 (set_scale changes it: 1 to 6 times the DS's)
constexpr u32 k_report = 96;  // each one's times: five, of 16 bytes, on a whole number of 32
constexpr int k_slots = 3;  // frames whose memory (commands, vertices, pixels, textures) the GPU may still be reading
constexpr u32 k_cmd_slice = 512u << 10;
constexpr u32 k_code_size = 1u << 20;   // (the filters are added when they are chosen)
constexpr int k_max_quads = 8, k_vtx = (k_max_quads + 3 + 2 * k_players) * 4;  // (the quads, the overlay's, the screens whole for a filter, and two for another console)
constexpr u32 k_screen_bytes = k_most_w * k_most_h * 4;
constexpr u32 k_cache = 1024;                  // textures kept decoded, from frame to frame
constexpr u32 k_stage_bytes = 6u << 20;        // the texels of the textures new in a frame
constexpr u32 k_max_pv = ds::k_polys * 8 * 3;    // the polygons' corners, as triangles
constexpr u32 k_ubo = 768;                     // the engine's block (toon table, alpha test), to the alignment
constexpr u32 k_cpu_gpu = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
// Command memory on the Switch 2 is kept out of the GPU's cache, as drako3d keeps its own ring: OunceWakerHD (6520a45) and
// Dusklight-NX2 report the queue faulting within a few frames with it cached.
#ifdef DS_DRAKO
constexpr u32 k_cmd_flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
#else
constexpr u32 k_cmd_flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
#endif
// descriptors: 0 and 1 the screens, 2 the larger 3D, 3 and 4 the screens' mixes (aux), 5 the overlay, 6 the layout's picture, 7 and
// 8 the screens put together for a filter (whole), 9 to 12 those at the DS's size (small: this picture's and the last's), 13 to 16 how the 3D
// takes part in the screens' pixels, two pictures each (mix: shaders/mix_a_fsh.glsl); as many again, a second DS's (5 and 6 unused); then the
// kept textures;
// samplers: 0 nearest, 1 linear, 2-10 the DS's wraps
constexpr u32 k_overlay = 5;
constexpr u32 k_back = 6, k_whole = 7, k_small = 9, k_mix = 13;
constexpr u32 k_each = 17;
constexpr u32 k_tex0 = k_each * k_players;
constexpr u32 k_images = k_tex0 + k_cache, k_samplers = 11;

u32 align_up(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }

using PVtx = ds::draw3d::Corner;

struct Image {
    DkMemBlock mem{};
    DkImage img;
    u32 w = 0, h = 0;
};

struct Slot {
    DkFence fence;
    bool fence_on = false;
};

struct CachedTex {
    Image im;
    u64 sum = 0;   // its parameters, bytes and palette
    u32 last = 0;  // the frame that last drew it
    bool live = false;
};

// a DS's pictures: the first's while the presenter is open, the second's while there is one
struct Player {
    DkMemBlock upload_mem{}, pvtx_mem{}, ubo_mem{};
    Image screen[2], aux[2], hi, hi_depth, whole[2], small[2][2], mix[2][2];
    ds::Around hi_around;       // how far past the screen hi goes
    u32 scale = 0;              // and how much larger than the DS's it is
    u32 hi_serial = 0;          // the 3D in it (Frame3D's; 0: none). Many games make one every two frames: it isn't drawn twice
    u32 last_3d[2] = {};        // the picture after the last one with the 3D on each screen (0: none yet)
    u32 base = 0;               // its first descriptor
    bool there = false;
    u32 w() const { return hi_around.w() * scale; }
    u32 h() const { return hi_around.h() * scale; }
};

struct State {
    DkDevice dev{};
    DkQueue queue{};
    DkCmdBuf cmd{};
    DkSwapchain swapchain{};
    DkMemBlock cmd_mem{}, code_mem{}, desc_mem{}, vtx_mem{}, stage_mem{}, ov_mem{}, report_mem{}, back_mem{};
    Player of[k_players];
    u32 staged = 0;                             // the bytes of stage_mem this frame has used
    bool bare = false;                          // a polygon was drawn without its texture, for want of room
    u32 code_at = 0;
    NWindow *win = nullptr;
    u32 win_w = k_w, win_h = k_h, refused = 0;  // the window's pixels; a height that couldn't be had
    int swaps = 2, want_swaps = 2;              // the display's images (pace)
    bool no_third = false;                      // (no memory for it)
    u64 pace_ns = 0;
    u32 pace_n = 0;
    int output = 0;                             // the option: the television's lines (0: as many as it has)
    Image swap[3], ov, back;
    DkShader vsh, fsh, pvsh, pfsh, ofsh, ssh, mfsh[2], qfsh;
    struct Compiled {
        DkShader sh;
        int state = 0;  // 1 there, -1 it couldn't be made
        std::string control;  // (its .dksh: deko3d reads the control part when it is bound)
    };
    std::vector<Compiled> filters;  // (by their places in the list)
    int filter = 0, flip = 0;
    bool filter_refused = false, new_code = false;
    u32 back_version = 0;                       // the layout's picture last copied
    u32 want_scale = k_scale;                   // the 3D picture's, as asked for (taken at the next frame)
    u32 ov_version = 0;                         // the overlay's pixels last copied
    int ov_box[4] = {0, 0, (int)k_w, (int)k_h};  // and the part of them with anything in it (at first, all: the picture has never been written)
    bool reported[k_slots] = {};                // the slot's GPU times were asked for
    u64 cost_filter = 0, cost_all = 0;          // (measured())
    u32 cost_n = 0;
    Stats stats;
    // the picture for another console (capture): drawn into share_im, copied to share_mem; which was asked for, and which the GPU is at (-1: none)
    Image share_im;
    DkMemBlock share_mem{};
    DkFence share_fence;
    int share_asked = -1, share_going = -1, share_failed = -1;
    Slot slot[k_slots];
    u32 frames = 0, frames3d = 0;
    bool failed = false;
    int errors = 0;
    std::vector<CachedTex> cache;              // (descriptor k_tex0 + its index)
    std::unordered_map<u64, u32> tex_map;     // (its sum: its index)
    u64 tex_hits = 0, tex_decoded = 0;
};
State *g;

void on_error(void *, const char *context, DkResult result, const char *message) {
    if (!g) return;
    if (result == DkResult_Success) {  // (a warning: drako3d's "present with a producer dependency failed", which it then does without)
        // (a GPU fault is told in many lines after "entered error state": all of them are wanted, whatever was said before)
        static int fault_lines = 0;
        if (message && strstr(message, "entered error state")) fault_lines = 400;
        if (fault_lines > 0 || g->errors < 8) fprintf(stderr, "[dk] a warning in %s: %s\n", context ? context : "?", message ? message : "");
        if (fault_lines > 0 && (--fault_lines & 15) == 0) fflush(stderr), fsync(fileno(stderr));
        g->errors++;
        return;
    }
    g->failed = true;
    if (g->errors++ < 8) fprintf(stderr, "[dk] deko3d refused something: error %d in %s: %s\n", (int)result, context ? context : "?",
                                 message ? message : "");
}

DkMemBlock block(u32 size, u32 flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, g->dev, align_up(std::max<u32>(size, 1), DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}

bool make_image(Image &im, u32 w, u32 h, u32 flags, DkImageFormat format = DkImageFormat_RGBA8_Unorm) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, g->dev);
    lm.flags = flags;
    lm.format = format;
    lm.dimensions[0] = w, lm.dimensions[1] = h;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    im.mem = block(align_up((u32)dkImageLayoutGetSize(&layout), std::max<u32>(dkImageLayoutGetAlignment(&layout), 0x1000)),
                   DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!im.mem) return false;
    dkImageInitialize(&im.img, &layout, im.mem, 0);
    im.w = w, im.h = h;
    return true;
}

// a .dksh: its control section, then its code
bool load_shader(DkShader &sh, const u8 *data, u32 size, DkStage stage) {
    struct {
        u32 magic, header_size, control_size, code_size, programs_off, num_programs;
    } hd;
    if (size < sizeof hd) return false;
    memcpy(&hd, data, sizeof hd);
    const u32 need = align_up(hd.code_size, DK_SHADER_CODE_ALIGNMENT);
    if (hd.magic != 0x48534b44u || hd.control_size < sizeof hd || !hd.code_size || (u64)hd.control_size + hd.code_size > size ||
        g->code_at + need + DK_SHADER_CODE_UNUSABLE_SIZE > k_code_size)
        return false;
    memcpy((u8 *)dkMemBlockGetCpuAddr(g->code_mem) + g->code_at, data + hd.control_size, hd.code_size);
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, g->code_mem, g->code_at);
    sm.control = data;
    sm.programId = 0;
    dkShaderInitialize(&sh, &sm);
    g->code_at += need;
    return dkShaderIsValid(&sh) && dkShaderGetStage(&sh) == stage;
}

DkImageDescriptor *image_desc() { return (DkImageDescriptor *)dkMemBlockGetCpuAddr(g->desc_mem); }
DkSamplerDescriptor *sampler_desc() { return (DkSamplerDescriptor *)(image_desc() + k_images); }

#ifdef DS_DRAKO
}  // namespace
}  // namespace dsdk
extern "C" void drako3d_lib_exit();  // (third_party/drako3d, source/ampere/dk_device.cpp)
namespace dsdk {
namespace {
#endif
void forget_player(Player &p) {
    for (Image *im : {&p.screen[0], &p.screen[1], &p.aux[0], &p.aux[1], &p.hi, &p.hi_depth, &p.whole[0], &p.whole[1], &p.small[0][0], &p.small[0][1],
                      &p.small[1][0], &p.small[1][1], &p.mix[0][0], &p.mix[0][1], &p.mix[1][0], &p.mix[1][1]})
        if (im->mem) dkMemBlockDestroy(im->mem);
    for (DkMemBlock m : {p.upload_mem, p.pvtx_mem, p.ubo_mem})
        if (m) dkMemBlockDestroy(m);
    p = Player{};
}
void close_all() {
    if (!g) return;
    if (g->queue) dkQueueWaitIdle(g->queue);
    if (g->queue) dkQueueDestroy(g->queue);
    if (g->cmd) dkCmdBufDestroy(g->cmd);
    if (g->swapchain) dkSwapchainDestroy(g->swapchain);
    for (Player &p : g->of) forget_player(p);
    for (Image *im : {&g->swap[0], &g->swap[1], &g->swap[2], &g->ov, &g->back, &g->share_im})
        if (im->mem) dkMemBlockDestroy(im->mem);
    for (CachedTex &c : g->cache)
        if (c.im.mem) dkMemBlockDestroy(c.im.mem);
    for (DkMemBlock m : {g->cmd_mem, g->code_mem, g->desc_mem, g->vtx_mem, g->stage_mem, g->ov_mem, g->report_mem, g->back_mem, g->share_mem})
        if (m) dkMemBlockDestroy(m);
    if (g->dev) dkDeviceDestroy(g->dev);
#ifdef DS_DRAKO
    drako3d_lib_exit();  // (drako3d keeps the GPU's session until exit()'s handlers: without this the next program gets no window)
#endif
    delete g;
    g = nullptr;
}

}  // namespace

namespace {
void describe(u32 at, const Image &im) {
    DkImageView v;
    dkImageViewDefaults(&v, &im.img);
    dkImageDescriptorInitialize(&image_desc()[at], &v, false, false);
}
// its larger 3D's picture, for the scale and what is around the screen (the GPU done with the old one)
bool size_3d(Player &p, u32 scale, const ds::Around &around) {
    if (p.hi.mem) dkMemBlockDestroy(p.hi.mem);
    if (p.hi_depth.mem) dkMemBlockDestroy(p.hi_depth.mem);
    p.hi = Image{}, p.hi_depth = Image{};
    p.scale = scale, p.hi_around = around, p.hi_serial = 0;
    if (!make_image(p.hi, p.w(), p.h(), DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine) ||
        !make_image(p.hi_depth, p.w(), p.h(), DkImageFlags_UsageRender, DkImageFormat_Z24S8))
        return false;
    return describe(p.base + 2, p.hi), true;
}
bool make_player(int which) {
    Player &p = g->of[which];
    p.there = true, p.base = (u32)which * k_each;
    p.upload_mem = block(k_slots * 4 * k_screen_bytes, k_cpu_gpu);
    p.pvtx_mem = block(k_slots * k_max_pv * sizeof(PVtx), k_cpu_gpu);
    p.ubo_mem = block(k_slots * k_ubo, k_cpu_gpu);
    bool ok = p.upload_mem && p.pvtx_mem && p.ubo_mem;
    for (int s = 0; s < 2 && ok; s++) {
        ok = make_image(p.screen[s], k_most_w, k_most_h, DkImageFlags_Usage2DEngine) && make_image(p.aux[s], k_most_w, k_most_h, DkImageFlags_Usage2DEngine);
        if (ok) describe(p.base + s, p.screen[s]), describe(p.base + 3 + s, p.aux[s]);
        for (int k = 0; k < 2 && ok; k++) {
            ok = make_image(p.mix[s][k], k_most_w, k_most_h, DkImageFlags_UsageRender);
            if (ok) describe(p.base + k_mix + s * 2 + k, p.mix[s][k]);
        }
    }
    return ok && size_3d(p, g->want_scale, {});
}
// the display's images and the swapchain, at win_w x win_h
bool make_window() {
    for (int i = 0; i < g->swaps; i++)
        if (!make_image(g->swap[i], g->win_w, g->win_h, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_UsagePresent)) return false;
    const DkImage *imgs[3] = {&g->swap[0].img, &g->swap[1].img, &g->swap[2].img};
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, g->dev, g->win, imgs, g->swaps);
    g->swapchain = dkSwapchainCreate(&sm);
    if (!g->swapchain) return false;
    dkSwapchainSetSwapInterval(g->swapchain, 1);
    return true;
}
bool window_again(u32 w, u32 h) {
    if (g->swapchain) dkSwapchainDestroy(g->swapchain), g->swapchain = nullptr;
    for (Image &im : g->swap)
        if (im.mem) dkMemBlockDestroy(im.mem), im = Image{};
    g->win_w = w, g->win_h = h;
    return make_window();
}
// With two images for the display the GPU can't begin a picture until the last one is shown, and has what is left of that refresh: a heavy
// filter at 1080 lines missed it every time, 30 pictures a second with the GPU idle for half of it. Then a third image: each picture is
// shown a refresh later, so two are kept while they are enough. Never back to two while the game is open: the display went on giving the
// third (seen in an emulator). ns: the GPU's time on a picture.
void pace(u64 ns) {
    g->pace_ns += ns;
    if (++g->pace_n < 30) return;
    const u64 one = g->pace_ns / g->pace_n;
    g->pace_ns = 0, g->pace_n = 0;
    if (one > 11000000) g->want_swaps = 3;
}
void swaps_step() {
    if (g->want_swaps == g->swaps || g->no_third) return;
    dkQueueWaitIdle(g->queue);
    const int was = g->swaps;
    g->swaps = g->want_swaps;
    if (!window_again(g->win_w, g->win_h)) {
        g->swaps = was;
        if (!window_again(g->win_w, g->win_h)) g->failed = true;
        g->no_third = true;
    }
    fprintf(stderr, "[dk] %d images for the display\n", g->swaps);
}
// before a picture: the console went into its dock or out of it, or the option changed (asked twice a second, and at once then)
void window_step() {
    static int docked = -1, asked = -1;
    static u32 next;
    const int d = appletGetOperationMode() == AppletOperationMode_Console;
    if (d == docked && asked == g->output && (s32)(g->frames - next) < 0) return;
    if (d != docked || asked != g->output) g->refused = 0;
    docked = d, asked = g->output, next = g->frames + 30;
    int w, h;
    output::size(asked, &w, &h);
    if ((u32)h == g->win_h || (u32)h == g->refused) return;
    dkQueueWaitIdle(g->queue);
    const u32 was_w = g->win_w, was_h = g->win_h;
    if (!window_again(w, h)) {
        g->refused = h;
        if (!window_again(was_w, was_h)) g->failed = true;
    }
    fprintf(stderr, "[dk] the picture goes out at %ux%u\n", g->win_w, g->win_h);
}
}  // namespace

bool open(NWindow *win, int output_lines) {
    if (g) return true;
    g = new State;
    g->win = win, g->output = output_lines;
    {
        int w, h;
        output::size(output_lines, &w, &h);
        g->win_w = w, g->win_h = h;
    }
    DkDeviceMaker dm;
    dkDeviceMakerDefaults(&dm);
    dm.cbDebug = on_error;
    g->dev = dkDeviceCreate(&dm);
    bool ok = g->dev != nullptr;
    if (ok) {
        DkQueueMaker qm;
        dkQueueMakerDefaults(&qm, g->dev);
        g->queue = dkQueueCreate(&qm);
        DkCmdBufMaker cm;
        dkCmdBufMakerDefaults(&cm, g->dev);
        g->cmd = dkCmdBufCreate(&cm);
        g->cmd_mem = block(k_slots * k_cmd_slice, k_cmd_flags);
        g->code_mem = block(k_code_size, k_cpu_gpu | DkMemBlockFlags_Code);
        g->desc_mem = block(k_images * sizeof(DkImageDescriptor) + k_samplers * sizeof(DkSamplerDescriptor), k_cpu_gpu);
        g->vtx_mem = block(k_slots * k_vtx * sizeof(Vtx), k_cpu_gpu);
        g->stage_mem = block(k_slots * k_stage_bytes, k_cpu_gpu);
        g->ov_mem = block(k_slots * k_w * k_h * 4, k_cpu_gpu);
        g->report_mem = block(k_slots * k_report, k_cpu_gpu);
        ok = g->queue && g->cmd && g->cmd_mem && g->code_mem && g->desc_mem && g->vtx_mem && g->stage_mem && g->ov_mem && g->report_mem;
    }
    ok = ok && load_shader(g->vsh, ds_screen_vsh, ds_screen_vsh_size, DkStage_Vertex) &&
         load_shader(g->fsh, ds_screen_fsh, ds_screen_fsh_size, DkStage_Fragment) &&
         load_shader(g->pvsh, ds_poly_vsh, ds_poly_vsh_size, DkStage_Vertex) &&
         load_shader(g->pfsh, ds_poly_fsh, ds_poly_fsh_size, DkStage_Fragment) &&
         load_shader(g->ofsh, ds_overlay_fsh, ds_overlay_fsh_size, DkStage_Fragment) &&
         load_shader(g->ssh, ds_small_fsh, ds_small_fsh_size, DkStage_Fragment) &&
         load_shader(g->mfsh[0], ds_mix_a_fsh, ds_mix_a_fsh_size, DkStage_Fragment) &&
         load_shader(g->mfsh[1], ds_mix_b_fsh, ds_mix_b_fsh_size, DkStage_Fragment) &&
         load_shader(g->qfsh, ds_quick_fsh, ds_quick_fsh_size, DkStage_Fragment);
    if (ok) memset(dkMemBlockGetCpuAddr(g->desc_mem), 0, dkMemBlockGetSize(g->desc_mem));
    ok = ok && make_player(0) && make_image(g->ov, k_w, k_h, DkImageFlags_Usage2DEngine);
    if (ok) {
        describe(k_overlay, g->ov);
        static const DkWrapMode k_wrap[3] = {DkWrapMode_ClampToEdge, DkWrapMode_Repeat, DkWrapMode_MirroredRepeat};
        for (u32 i = 0; i < k_samplers; i++) {
            DkSampler s;
            dkSamplerDefaults(&s);
            s.minFilter = s.magFilter = i == 1 ? DkFilter_Linear : DkFilter_Nearest;  // (the DS's pixels and texels: nearest)
            s.wrapMode[0] = s.wrapMode[1] = DkWrapMode_ClampToEdge;
            if (i >= 2) s.wrapMode[0] = k_wrap[(i - 2) / 3], s.wrapMode[1] = k_wrap[(i - 2) % 3];
            dkSamplerDescriptorInitialize(&sampler_desc()[i], &s);
        }
        ok = make_window();
        if (!ok && g->win_h != k_h) ok = window_again(k_w, k_h);
    }
    if (!ok || g->failed) {
        fprintf(stderr, "[dk] the GPU couldn't be set up: the CPU scales the screens\n");
        close_all();
        return false;
    }
    fprintf(stderr, "[dk] the screens are put in the picture by the GPU (deko3d), the 3D drawn at %ux%u, the picture sent out at %ux%u\n", g->of[0].w(), g->of[0].h(), g->win_w, g->win_h);
    return true;
}

namespace {

// The 3D picture drawn again, larger, into the DS's hi: the polygons as the DS's rendering engine drew them (opaque ones
// first, then the translucent), their textures decoded from the picture's own texture memory.
void draw_3d(DkCmdBuf cmd, int si, const Player &pl, const ds::Frame3D &f) {
    u8 *stage = (u8 *)dkMemBlockGetCpuAddr(g->stage_mem) + (size_t)si * k_stage_bytes;
    const DkGpuAddr stage_gpu = dkMemBlockGetGpuAddr(g->stage_mem) + (u64)si * k_stage_bytes;
    u32 &staged = g->staged;
    std::unordered_map<u64, u32> made;  // (the texture's parameters and palette: its descriptor, this frame)
    const bool blending = f.disp3d & 8;
    const u32 now = g->frames;

    // a polygon's texture: its descriptor (0: none). Decoded once and kept while its bytes and palette stay the same.
    auto texture_of = [&](const ds::Poly3D &p) -> u32 {
        ds::draw3d::Texture tx;
        if (!ds::draw3d::texture_of(f, p, &tx)) return 0;
        const u64 key = tx.key;
        auto it = made.find(key);
        if (it != made.end()) return it->second;
        const u32 w = tx.w, h = tx.h;
        const u64 sum = ds::draw3d::look_of(f, p, tx);
        auto hit = g->tex_map.find(sum);
        if (hit != g->tex_map.end()) {
            g->cache[hit->second].last = now;
            g->tex_hits++;
            return made[key] = k_tex0 + hit->second;
        }
        if (staged + w * h * 4 > k_stage_bytes) return g->bare = true, made[key] = 0;
        // a place for it: a free one, else the one longest unused (not by a frame the GPU may still be drawing)
        int at = -1;
        u32 oldest = ~0u;
        for (u32 i = 0; i < g->cache.size(); i++) {
            const CachedTex &c = g->cache[i];
            if (!c.live) {
                at = (int)i;
                break;
            }
            if (now - c.last > (u32)k_slots && c.last < oldest) oldest = c.last, at = (int)i;
        }
        if (at < 0) {
            if (g->cache.size() >= k_cache) return g->bare = true, made[key] = 0;
            g->cache.push_back(CachedTex{});
            at = (int)g->cache.size() - 1;
        }
        CachedTex &c = g->cache[at];
        if (c.live) g->tex_map.erase(c.sum);
        if (c.im.mem && (c.im.w != w || c.im.h != h)) {
            dkMemBlockDestroy(c.im.mem);
            c.im = Image{};
        }
        if (!c.im.mem && !make_image(c.im, w, h, DkImageFlags_Usage2DEngine)) {
            c.live = false;
            return g->bare = true, made[key] = 0;
        }
        c.live = true, c.sum = sum, c.last = now;
        g->tex_map[sum] = (u32)at;
        g->tex_decoded++;
        ds::draw3d::decode(f, p, w, h, (u32 *)(stage + staged));
        DkImageView v;
        dkImageViewDefaults(&v, &c.im.img);
        const DkCopyBuf src{stage_gpu + staged, 0, 0};
        const DkImageRect r{0, 0, 0, w, h, 1};
        dkCmdBufCopyBufferToImage(cmd, &src, &v, &r, 0);
        dkImageDescriptorInitialize(&image_desc()[k_tex0 + at], &v, false, false);
        staged += align_up(w * h * 4, 256);
        return made[key] = k_tex0 + (u32)at;
    };

    // the corners, as triangles, in the order drawn: each run of polygons drawn alike is one draw
    std::vector<ds::draw3d::Run> runs;
    ds::draw3d::corners(f, (PVtx *)dkMemBlockGetCpuAddr(pl.pvtx_mem) + (size_t)si * k_max_pv, k_max_pv, runs, texture_of);
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    // the engine's block: the toon table, the alpha test's reference, highlight
    float *ub = (float *)((u8 *)dkMemBlockGetCpuAddr(pl.ubo_mem) + (size_t)si * k_ubo);
    ds::draw3d::engine_block(f, ub);

    DkImageView target, depth;
    dkImageViewDefaults(&target, &pl.hi.img);
    dkImageViewDefaults(&depth, &pl.hi_depth.img);
    dkCmdBufBindRenderTarget(cmd, &target, &depth);
    const DkViewport vp{0.0f, 0.0f, (float)pl.w(), (float)pl.h(), 0.0f, 1.0f};
    const DkScissor sc{0, 0, pl.w(), pl.h()};
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    float cc[4], cd;
    ds::draw3d::clear_of(f, cc, &cd);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, cc[0], cc[1], cc[2], cc[3]);
    dkCmdBufClearDepthStencil(cmd, true, cd, 0xff, 0);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;  // (the DS's engine kept only the sides it draws)
    dkCmdBufBindRasterizerState(cmd, &rs);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(cmd, &cw);
    const DkShader *sh[2] = {&g->pvsh, &g->pfsh};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, dkMemBlockGetGpuAddr(pl.ubo_mem) + (u64)si * k_ubo, k_ubo);
    const DkVtxAttribState attr[3] = {{0, 0, offsetof(PVtx, pos), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(PVtx, color), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(PVtx, uv_mode), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0}};
    dkCmdBufBindVtxAttribState(cmd, attr, 3);
    const DkVtxBufferState buf{sizeof(PVtx), 0};
    dkCmdBufBindVtxBufferState(cmd, &buf, 1);
    const u32 vbytes = k_max_pv * sizeof(PVtx);
    dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(pl.pvtx_mem) + (u64)si * vbytes, vbytes);
    DkBlendState bs;
    dkBlendStateDefaults(&bs);
    bs.srcColorBlendFactor = bs.srcAlphaBlendFactor = DkBlendFactor_SrcAlpha;
    bs.dstColorBlendFactor = bs.dstAlphaBlendFactor = DkBlendFactor_InvSrcAlpha;
    dkCmdBufBindBlendState(cmd, 0, &bs);
    for (const ds::draw3d::Run &r : runs) {
        if (!r.count) continue;
        DkDepthStencilState ds;
        dkDepthStencilStateDefaults(&ds);
        ds.depthTestEnable = true;
        ds.depthWriteEnable = r.write_depth;
        ds.depthCompareOp = r.equal ? DkCompareOp_Lequal : DkCompareOp_Less;
        dkCmdBufBindDepthStencilState(cmd, &ds);
        DkColorState cs;
        dkColorStateDefaults(&cs);
        dkColorStateSetBlendEnable(&cs, 0, r.translucent && blending);
        dkCmdBufBindColorState(cmd, &cs);
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(r.tex, 2 + r.wrap));
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, r.count, 1, r.first, 0);
    }
    dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
}

}  // namespace

void set_scale(u32 s) {
    if (g) g->want_scale = std::clamp<u32>(s, 1, 6);
}
u32 scale() { return g ? g->of[0].scale : 0; }
void set_filter(int at) {
    if (g) g->filter = at, g->filter_refused = false;
}
bool filter_refused() { return g && g->filter_refused; }
bool measured(float &filter, float &all) {
    if (!g || !g->cost_n) return false;
    filter = (float)((double)g->cost_filter / 1e6 / g->cost_n), all = (float)((double)g->cost_all / 1e6 / g->cost_n);
    g->cost_filter = g->cost_all = 0, g->cost_n = 0;
    return true;
}
void set_output(int lines) {
    if (g) g->output = lines;
}

void capture(int screen) {
    if (g) g->share_asked = std::clamp(screen, 0, 2);
}
bool captured(const u32 **px, int *w, int *h, int *screen) {
    if (!g) return false;
    if (g->share_failed >= 0) return *px = nullptr, *w = *h = 0, *screen = g->share_failed, g->share_failed = -1, true;
    if (g->share_going < 0 || dkFenceWait(&g->share_fence, 0) != DkResult_Success) return false;
    const Shared to = shared_places(*screen = g->share_going);
    dkMemBlockFlushCpuCache(g->share_mem, 0, to.w * to.h * 4);  // (nothing of it was written here: what the CPU may have kept of the last one goes)
    *px = (const u32 *)dkMemBlockGetCpuAddr(g->share_mem), *w = to.w, *h = to.h;
    g->share_going = -1;
    return true;
}

Stats take_stats() {
    if (!g) return {};
    const Stats s = g->stats;
    g->stats = {};
    return s;
}

namespace {
// The filter chosen (null: none, or a plain one). The program's own are compiled with it; one of the player's, here, the first time (a
// second or so), and kept in 3ds-nx/filters/compiled
u64 text_hash(const std::string &s) {
    u64 h = 0xcbf29ce484222325ull;
    for (char c : s) h = (h ^ (u8)c) * 0x100000001b3ull;
    return h;
}
bool load_kept(State::Compiled &c, std::string data) {  // (load_shader keeps a pointer into it: aligned as deko3d wants it)
    c.control = std::move(data);
    return load_shader(c.sh, (const u8 *)c.control.data(), (u32)c.control.size(), DkStage_Fragment);
}
// The compiler recurses, and the thread that draws has 64 KB of stack: it runs on one of its own, at that thread's priority and on its core
// (on the Switch 2 uam_compile_mem does so itself)
bool compile(const std::string &text, void **made, unsigned *size) {
    if (!uam_compile_mem) return false;
#ifdef DS_DRAKO
    return uam_compile_mem(0, text.c_str(), made, size) != 0;
#else
    struct Job {
        const char *text;
        void **made;
        unsigned *size;
        int ok;
    } job{text.c_str(), made, size, 0};
    Thread t;
    s32 prio = 0x2c;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    const auto run = [](void *p) {
        Job &j = *(Job *)p;
        j.ok = uam_compile_mem(0, j.text, j.made, j.size);
    };
    if (R_FAILED(threadCreate(&t, run, &job, nullptr, 8u << 20, prio, (int)svcGetCurrentProcessorNumber()))) return false;
    if (R_SUCCEEDED(threadStart(&t))) threadWaitForExit(&t);
    threadClose(&t);
    return job.ok != 0;
#endif
}
const DkShader *filter_shader() {
    const std::vector<filters::Filter> &l = filters::list();
    if (g->filter < filters::PLAIN || g->filter >= (int)l.size()) return nullptr;
    if (g->filters.size() < l.size()) g->filters.resize(l.size());
    State::Compiled &c = g->filters[(size_t)g->filter];
    if (!c.state) {
        const filters::Filter &f = l[(size_t)g->filter];
        const std::string text = ds_filter_head + f.text + (f.keeps_3d ? ds_filter_tail_3d : ds_filter_tail);
        const u64 h = text_hash(text), t0 = armGetSystemTick();
        c.state = -1;
        for (const DsFilter *k = ds_filters; k->data; k++)
            if (k->hash == h && load_shader(c.sh, k->data, k->size, DkStage_Fragment)) c.state = 1;
        if (c.state < 0) {
            const std::string folder = std::string(filters::folder()) + "/compiled";
            char name[48];
#ifdef DS_DRAKO
            snprintf(name, sizeof name, "/%016llx-2.dksh", (unsigned long long)h);
#else
            snprintf(name, sizeof name, "/%016llx.dksh", (unsigned long long)h);
#endif
            std::string data;
            if (FILE *in = fopen((folder + name).c_str(), "rb")) {
                char b[4096];
                for (size_t n; (n = fread(b, 1, sizeof b, in)) > 0;) data.append(b, n);
                fclose(in);
            }
            if (!data.empty() && load_kept(c, data)) c.state = 1;
            void *made = nullptr;
            unsigned n = 0;
            if (c.state < 0 && compile(text, &made, &n) && made) {
                data.assign((const char *)made, n), free(made);
                if (load_kept(c, data)) c.state = 1;
                mkdir(folder.c_str(), 0777);
                if (FILE *o = c.state > 0 ? fopen((folder + name).c_str(), "wb") : nullptr) fwrite(data.data(), 1, data.size(), o), fclose(o);
            }
            fprintf(stderr, "[filter] %s: %s in %llu ms\n", f.file.c_str(), c.state > 0 ? "compiled" : "NOT compiled",
                    (unsigned long long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
        }
        g->new_code = true;
    }
    g->filter_refused = c.state < 0;
    return c.state > 0 ? &c.sh : nullptr;
}
// a picture of that size to draw into, made again when its size isn't that (the GPU done with the old one)
bool sized(Image &im, u32 at, u32 w, u32 h) {
    if (im.mem && im.w == w && im.h == h) return true;
    dkQueueWaitIdle(g->queue);
    if (im.mem) dkMemBlockDestroy(im.mem);
    im = Image{};
    if (!make_image(im, w, h, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine)) return false;
    return describe(at, im), true;
}
void copy_in(DkCmdBuf cmd, DkGpuAddr from, Image &to, u32 w, u32 h, u32 y = 0) {  // (into its rows from y on)
    DkImageView v;
    dkImageViewDefaults(&v, &to.img);
    const DkCopyBuf src{from, 0, 0};
    const DkImageRect r{0, y, 0, w, h, 1};
    dkCmdBufCopyBufferToImage(cmd, &src, &v, &r, 0);
}
void draw_to(DkCmdBuf cmd, const Image &im) {
    DkImageView target;
    dkImageViewDefaults(&target, &im.img);
    dkCmdBufBindRenderTarget(cmd, &target, nullptr);
    const DkViewport all{0.0f, 0.0f, (float)im.w, (float)im.h, 0.0f, 1.0f};
    const DkScissor all_s{0, 0, im.w, im.h};
    dkCmdBufSetViewports(cmd, 0, &all, 1);
    dkCmdBufSetScissors(cmd, 0, &all_s, 1);
}
void blending(DkCmdBuf cmd, bool on) {
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkColorStateSetBlendEnable(&cs, 0, on);
    dkCmdBufBindColorState(cmd, &cs);
}
}  // namespace

bool frame(const Screens *players, int n, const Quad *quads, int count, const u32 *overlay, u32 overlay_version) {
    if (!g || g->failed) return false;
    window_step();
    swaps_step();
    if (g->failed) return false;
    const int si = (int)(g->frames % k_slots);
    Slot &sl = g->slot[si];
    if (sl.fence_on) dkFenceWait(&sl.fence, -1);
    const u64 c0 = armGetSystemTick();
    count = std::min(count, k_max_quads);
    // the GPU's time on this slot's last frame (its timestamps: at the start, the end, after the 3D, after the screens put together for a
    // filter, and after the screens on the display)
    u8 *rep_cpu = (u8 *)dkMemBlockGetCpuAddr(g->report_mem) + si * k_report;
    const DkGpuAddr rep_gpu = dkMemBlockGetGpuAddr(g->report_mem) + (u64)si * k_report;
    if (g->reported[si]) {
        u64 at[5];
        for (int i = 0; i < 5; i++) memcpy(&at[i], rep_cpu + i * 16 + 8, 8);
        const u64 ns = at[1] > at[0] ? dkTimestampToNs(at[1] - at[0]) : 0;
        if (ns && ns < 1000000000ull) {
            g->stats.gpu_ns += ns, g->stats.gpu_frames++, pace(ns);
            if (at[2] >= at[0] && at[3] >= at[2]) g->stats.gpu_3d += dkTimestampToNs(at[2] - at[0]), g->stats.gpu_whole += dkTimestampToNs(at[3] - at[2]);
            if (at[4] >= at[2] && at[2]) g->cost_filter += dkTimestampToNs(at[4] - at[2]), g->cost_all += dkTimestampToNs(at[4] - at[0]), g->cost_n++;  // (without the menu, which isn't there in play)
        }
    }
    // a second DS begins, or is gone
    n = std::clamp(n, 1, k_players);
    if ((n == 2) != g->of[1].there) {
        dkQueueWaitIdle(g->queue);
        if (n == 1) forget_player(g->of[1]);
        else if (!make_player(1)) {
            fprintf(stderr, "[dk] no memory for the second DS's pictures\n");
            g->failed = true;
            return false;
        }
    }
    bool any3d[k_players] = {}, hi[k_players] = {};
    for (int p = 0; p < n; p++) {
        const ds::Frame3D *f3d = players[p].f3d;
        const bool some = f3d && ds::draw3d::any(*f3d);
        any3d[p] = some && players[p].aux[0];
        // a new size for the 3D picture: made again, once the GPU is done with the old one
        Player &pl = g->of[p];
        const bool other_around = some && (f3d->around.x != pl.hi_around.x || f3d->around.y != pl.hi_around.y);
        if (g->want_scale == pl.scale && !other_around) continue;
        dkQueueWaitIdle(g->queue);
        const u32 old = pl.scale;
        if (!size_3d(pl, g->want_scale, other_around ? f3d->around : pl.hi_around)) {
            fprintf(stderr, "[dk] the 3D picture couldn't be made at %ux%u\n", pl.w(), pl.h());
            g->failed = true;
            return false;
        }
        fprintf(stderr, "[dk] the 3D drawn %ux larger, %ux%u (was %ux)\n", pl.scale, pl.w(), pl.h(), old);
    }

    // a filter: the pictures it needs, of the sizes this picture has
    bool used[k_players][2] = {};
    const auto whose = [&](const Quad &q) { return std::min(q.screen >> 1, n - 1); };
    for (int i = 0; i < count; i++) used[whose(quads[i])][quads[i].screen & 1] = true;
    const DkShader *filter = filter_shader();
    const int plain = g->filter < filters::PLAIN ? g->filter : 0;
    // (a screen with none of the 3D is put together at the DS's size. One that had it lately isn't: some games have it on one and the other by turns)
    int large[k_players][2] = {};
    bool with_3d[k_players][2] = {};
    for (int k = 0; k < 2 * n && filter; k++) {
        const int p = k >> 1, s = k & 1;
        const Screens &screens = players[p];
        Player &pl = g->of[p];
        if (any3d[p] && used[p][s] && has_3d(screens.px[s], screens.around[s])) pl.last_3d[s] = g->frames + 1;
        with_3d[p][s] = any3d[p] && pl.last_3d[s] && g->frames - pl.last_3d[s] + 1 < 120;
        large[p][s] = with_3d[p][s] ? (int)pl.scale : 1;
    }
    for (int k = 0; k < 2 * n && filter; k++) {
        const int p = k >> 1, s = k & 1, by = large[p][s];
        Player &pl = g->of[p];
        const u32 w = players[p].around[s].w(), h = players[p].around[s].h();
        if (used[p][s] && !(sized(pl.whole[s], pl.base + k_whole + s, w * by, h * by) && sized(pl.small[s][0], pl.base + k_small + s * 2, w, h) &&
                            sized(pl.small[s][1], pl.base + k_small + s * 2 + 1, w, h)))
            filter = nullptr, g->filter = 0, g->filter_refused = true;  // (no memory for them)
    }
    // the picture for another console (of the first DS's screens): both its screens' pixels are wanted, in the layout or not
    bool shared[2] = {};
    Shared share_to{};
    const bool share = g->share_asked >= 0 && g->share_going < 0;
    if (share) {
        if (!g->share_mem) g->share_mem = block(400 * 480 * 4, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
        if (!g->share_im.mem) make_image(g->share_im, 400, 480, DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine);
        if (g->share_mem && g->share_im.mem) share_to = shared_places(g->share_asked), shared[0] = share_to.has[0], shared[1] = share_to.has[1], g->share_going = g->share_asked;
        else g->share_failed = g->share_asked;
        g->share_asked = -1;
    }
    // the layout's picture, when it is another
    const Screens &screens = players[0];
    const bool new_back = screens.picture && screens.picture_version != g->back_version;
    if (new_back) {
        dkQueueWaitIdle(g->queue);
        if (!g->back_mem) g->back_mem = block(k_w * k_h * 4, k_cpu_gpu);
        if (!g->back.mem && make_image(g->back, k_w, k_h, DkImageFlags_Usage2DEngine)) describe(k_back, g->back);
        if (g->back_mem) memcpy(dkMemBlockGetCpuAddr(g->back_mem), screens.picture, k_w * k_h * 4);
        g->back_version = screens.picture_version;
    }

    dkCmdBufClear(g->cmd);
    dkCmdBufAddMemory(g->cmd, g->cmd_mem, (u32)si * k_cmd_slice, k_cmd_slice);
    DkCmdBuf cmd = g->cmd;
    dkCmdBufBarrier(cmd, DkBarrier_Full, 0);  // (the last frame's drawing done before this one's starts over its pictures)
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, rep_gpu);
    const DkGpuAddr desc = dkMemBlockGetGpuAddr(g->desc_mem);
    dkCmdBufBindImageDescriptorSet(cmd, desc, k_images);
    dkCmdBufBindSamplerDescriptorSet(cmd, desc + k_images * sizeof(DkImageDescriptor), k_samplers);

    // the screens' pixels, and with a 3D picture, how it takes part in them (aux)
    for (int p = 0; p < n; p++) {
        Player &pl = g->of[p];
        u8 *up = (u8 *)dkMemBlockGetCpuAddr(pl.upload_mem) + (size_t)si * 4 * k_screen_bytes;
        const DkGpuAddr up_gpu = dkMemBlockGetGpuAddr(pl.upload_mem) + (u64)si * 4 * k_screen_bytes;
        for (int s = 0; s < 4; s++) {
            const u32 *from = s < 2 ? players[p].px[s] : players[p].aux[s - 2];
            if (!(used[p][s & 1] || (!p && shared[s & 1])) || (s >= 2 && !players[p].f3d) || !from) continue;
            const u32 w = players[p].around[s & 1].w(), h = players[p].around[s & 1].h();
            memcpy(up + s * k_screen_bytes, from, w * h * 4);
            copy_in(cmd, up_gpu + (u64)s * k_screen_bytes, s < 2 ? pl.screen[s] : pl.aux[s - 2], w, h);
        }
    }
    if (new_back && g->back.mem && g->back_mem) copy_in(cmd, dkMemBlockGetGpuAddr(g->back_mem), g->back, k_w, k_h);
    // the overlay's pixels, when they changed
    if (overlay && overlay_version != g->ov_version) {
        // (the rows with something in them, now or in the last one)
        const int was0 = g->ov_box[1], was1 = g->ov_box[3];
        const bool some = drawn_part(overlay, k_w, k_h, g->ov_box);
        const int y0 = some ? std::min(was0, g->ov_box[1]) : was0, y1 = some ? std::max(was1, g->ov_box[3]) : was1;
        if (!some) g->ov_box[0] = g->ov_box[1] = g->ov_box[2] = g->ov_box[3] = 0;
        if (y0 < y1) {
            u8 *op = (u8 *)dkMemBlockGetCpuAddr(g->ov_mem) + (size_t)si * k_w * k_h * 4;
            memcpy(op, overlay + (size_t)y0 * k_w, (size_t)(y1 - y0) * k_w * 4);
            copy_in(cmd, dkMemBlockGetGpuAddr(g->ov_mem) + (u64)si * k_w * k_h * 4, g->ov, k_w, y1 - y0, y0);
        }
        g->ov_version = overlay_version;
    }
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | (g->new_code ? DkInvalidateFlags_Shader : 0));
    g->new_code = false;

    // the 3D, larger
    g->staged = 0;
    for (int p = 0; p < n; p++) {
        if (!any3d[p]) continue;
        const ds::Frame3D &f = *players[p].f3d;
        Player &pl = g->of[p];
        const u32 serial = f.serial;
        if (!serial || pl.hi_serial != serial) g->bare = false, draw_3d(cmd, si, pl, f), pl.hi_serial = g->bare ? 0 : serial;
        hi[p] = true;
        if (hi[p]) g->frames3d++, g->stats.polys += f.npolys;
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, rep_gpu + 32);

    // the quads, the overlay's (the whole picture), and each screen whole for a filter
    Vtx *vt = (Vtx *)dkMemBlockGetCpuAddr(g->vtx_mem) + (size_t)si * k_vtx;
    for (int i = 0; i < count; i++) {
        const int p = whose(quads[i]), s = quads[i].screen & 1;
        quad_corners(quads[i], players[p].around[s], g->of[p].hi_around, hi[p], large[p][s], plain, (float)g->win_h, g->frames, &vt[i * 4]);
        if (!filter) in_texture(&vt[i * 4], (float)k_most_w, (float)k_most_h);
    }
    for (int k = 0; k < 4; k++) vt[count * 4 + k] = {{(k & 1) * 2 - 1.0f, 1.0f - (k >> 1) * 2, (float)(k & 1), (float)(k >> 1)}, {}, {1}, {}};
    for (int k = 0; k < 2 * n; k++) whole_corners(players[k >> 1].around[k & 1], g->of[k >> 1].hi_around, hi[k >> 1] && with_3d[k >> 1][k & 1], true, &vt[(count + 1 + k) * 4]);
    const int at_shared = count + 1 + 2 * n;
    for (int s = 0; s < 2; s++)
        if (shared[s]) shared_corners(share_to, s, screens.around[s], g->of[0].hi_around, hi[0], 400, 480, &vt[(at_shared + s) * 4]);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd, &rs);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(cmd, &cw);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = ds.depthWriteEnable = false;
    dkCmdBufBindDepthStencilState(cmd, &ds);
    DkVtxAttribState attr[4];
    for (u32 i = 0; i < 4; i++) attr[i] = {0, 0, i * 16, DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0};
    dkCmdBufBindVtxAttribState(cmd, attr, 4);
    const DkVtxBufferState buf{sizeof(Vtx), 0};
    dkCmdBufBindVtxBufferState(cmd, &buf, 1);
    const u32 vbytes = k_vtx * sizeof(Vtx);
    dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(g->vtx_mem) + (u64)si * vbytes, vbytes);
    const auto shader = [&](const DkShader &f) {
        const DkShader *sh[2] = {&g->vsh, &f};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
    };
    const auto use = [&](u32 unit, u32 image_at, u32 sampler) { dkCmdBufBindTexture(cmd, DkStage_Fragment, unit, dkMakeTextureHandle(image_at, sampler)); };
    const auto strip = [&](int at) { dkCmdBufDraw(cmd, DkPrimitive_TriangleStrip, 4, 1, (u32)at * 4, 0); };
    if (shared[0] || shared[1]) {  // the picture for another console, and its copy where the CPU reads it
        blending(cmd, false);
        draw_to(cmd, g->share_im);
        dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
        shader(g->fsh);
        use(1, 2, 1);
        for (int s = 0; s < 2; s++) {
            if (!shared[s]) continue;
            const int x = s ? share_to.x[1] : 0, w = s ? 320 : 400;  // (the top one's sides have room for what is drawn past the DS's own)
            const DkScissor part{(u32)x, (u32)(share_to.h - share_to.y[s] - 240), (u32)w, 240};
            dkCmdBufSetScissors(cmd, 0, &part, 1);
            use(0, s, 0), use(2, 3 + s, 0), strip(at_shared + s);
        }
        dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
        DkImageView v;
        dkImageViewDefaults(&v, &g->share_im.img);
        const DkImageRect r{0, 0, 0, (u32)share_to.w, (u32)share_to.h, 1};
        const DkCopyBuf dst{dkMemBlockGetGpuAddr(g->share_mem), 0, 0};
        dkCmdBufCopyImageToBuffer(cmd, &v, &r, &dst, 0);
    }
    if (filter) {  // the screens put together, larger if the 3D is, and at the DS's size
        blending(cmd, false);
        g->flip ^= 1;
        shader(g->fsh);
        for (int k = 0; k < 2 * n; k++) {
            const Player &pl = g->of[k >> 1];
            const int s = k & 1;
            if (used[k >> 1][s]) draw_to(cmd, pl.whole[s]), use(0, pl.base + s, 0), use(1, pl.base + 2, 1), use(2, pl.base + 3 + s, 0), strip(count + 1 + k);
        }
        dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
        shader(g->ssh);
        for (int k = 0; k < 2 * n; k++) {
            const Player &pl = g->of[k >> 1];
            const int s = k & 1;
            if (used[k >> 1][s]) draw_to(cmd, pl.small[s][g->flip]), use(0, pl.base + k_whole + s, 1), strip(count + 1 + k);
        }
        dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
    }
    if (!filter) {  // how the 3D takes part in the screens' pixels, for quick_fsh.glsl
        blending(cmd, false);
        bool any = false;
        for (int k = 0; k < 2 * n; k++) {
            const Player &pl = g->of[k >> 1];
            const int s = k & 1;
            if (!used[k >> 1][s] || !hi[k >> 1]) continue;
            const float w = (float)players[k >> 1].around[s].w(), h = (float)players[k >> 1].around[s].h();
            const DkViewport part{0.0f, 0.0f, w, h, 0.0f, 1.0f};
            for (int m = 0; m < 2; m++) {
                draw_to(cmd, pl.mix[s][m]), dkCmdBufSetViewports(cmd, 0, &part, 1);
                shader(g->mfsh[m]), use(0, pl.base + s, 0), use(2, pl.base + 3 + s, 0), strip(count + 1 + k);
            }
            any = true;
        }
        if (any) dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, rep_gpu + 48);
    u64 cpu_ns = armTicksToNs(armGetSystemTick() - c0);

    const int image = dkQueueAcquireImage(g->queue, g->swapchain);  // (waits for the display to give one back)
    const u64 c1 = armGetSystemTick();
    if (image < 0 || image >= g->swaps || g->failed) {
        g->failed = true;
        return false;
    }
    draw_to(cmd, g->swap[image]);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
    blending(cmd, true);
    DkBlendState bs;
    dkBlendStateDefaults(&bs);
    bs.srcColorBlendFactor = bs.srcAlphaBlendFactor = DkBlendFactor_SrcAlpha;
    bs.dstColorBlendFactor = bs.dstAlphaBlendFactor = DkBlendFactor_InvSrcAlpha;
    dkCmdBufBindBlendState(cmd, 0, &bs);
    const auto whole_picture = [&](u32 image_at, u32 sampler) { shader(g->ofsh), use(0, image_at, sampler), strip(count); };
    const bool back = screens.picture && g->back.mem;
    if (back && !screens.picture_front) whole_picture(k_back, 0);
    shader(filter ? *filter : g->qfsh);
    for (int i = 0; i < count; i++) {
        const u32 s = quads[i].screen & 1, base = g->of[whose(quads[i])].base, small = base + k_small + s * 2;
        if (filter) use(0, base + k_whole + s, 1), use(1, small + g->flip, 1), use(2, small + (g->flip ^ 1), 1);
        else use(0, base + s, 1), use(1, base + 2, 1), use(2, base + k_mix + s * 2, 1), use(3, base + k_mix + s * 2 + 1, 1);
        strip(i);
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, rep_gpu + 64);
    if (back && screens.picture_front) whole_picture(k_back, 0);
    if (overlay && g->ov_box[0] < g->ov_box[2]) {
        // only where there is something: all of the picture blended with nothing, for a line of text, took a Switch 1 4 ms at 1080 lines (GPU at 307 MHz)
        const int up = (int)g->win_h, x0 = std::max(g->ov_box[0] * up / (int)k_h - 2, 0), y0 = std::max(g->ov_box[1] * up / (int)k_h - 2, 0);
        const int x1 = std::min(g->ov_box[2] * up / (int)k_h + 3, (int)g->win_w), y1 = std::min(g->ov_box[3] * up / (int)k_h + 3, up);
        const DkScissor part{(u32)x0, (u32)y0, (u32)(x1 - x0), (u32)(y1 - y0)};
        dkCmdBufSetScissors(cmd, 0, &part, 1);
        whole_picture(k_overlay, 0);
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, rep_gpu + 16);
    g->reported[si] = true;
    if (shared[0] || shared[1]) dkCmdBufSignalFence(cmd, &g->share_fence, true);  // (the GPU's cache written out: the CPU reads it)
    dkCmdBufSignalFence(cmd, &sl.fence, false);
    sl.fence_on = true;
    dkQueueSubmitCommands(g->queue, dkCmdBufFinishList(cmd));
    dkQueuePresentImage(g->queue, g->swapchain, image);
    cpu_ns += armTicksToNs(armGetSystemTick() - c1);
    g->stats.cpu_ns += cpu_ns, g->stats.frames++;
    g->frames++;
    // (the first pictures, in the card's log at once: if the console stops there, the log says after which)
    if (const u64 n = g->frames; n == 1 || n == 10 || n == 60 || n == 180 || n == 600) {
        fprintf(stderr, "[dk] %llu pictures shown\n", (unsigned long long)n);
        fflush(stderr);
        fsync(fileno(stderr));
    }
    if (dkQueueIsInErrorState(g->queue)) {
        if (!g->failed) fprintf(stderr, "[dk] the GPU's queue is in its error state\n");
        g->failed = true;
    }
    return !g->failed;
}

void close() {
    if (!g) return;
    fprintf(stderr, "[dk] %u frames presented, %u with the 3D drawn larger%s\n", g->frames, g->frames3d,
            g->failed ? "; stopped at an error" : "");
    fprintf(stderr, "[dk] textures: %llu decoded, %llu found kept, %zu kept at the end\n", (unsigned long long)g->tex_decoded,
            (unsigned long long)g->tex_hits, g->cache.size());
    close_all();
}

}  // namespace dsdk
