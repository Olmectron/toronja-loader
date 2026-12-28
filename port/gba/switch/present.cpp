// The game's pictures on the display (present.h). The swapchain's pictures are of the largest size a display of this console has; what is drawn,
// and shown, is their corner of as many pixels as the present one has (a television's, or the console's own screen's). deko3d's conventions: clip y +1 is the top row, a texture's first row is v 0.
#include "present.h"
#include "filters.h"
#include "../../switch/output_size.h"

#include <deko3d.h>

#include <algorithm>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include <map>

// the build's compiled shaders (tools/switch/gba_files.py, from shaders/*.glsl)
extern "C" {
extern const u8 gbx_screen_vsh[], gbx_screen_fsh[], gbx_over_fsh[];
extern const u32 gbx_screen_vsh_size, gbx_screen_fsh_size, gbx_over_fsh_size;
}
#ifdef GBX_DRAKO
extern "C" void drako3d_lib_exit();  // (third_party/drako3d, source/ampere/dk_device.cpp)
#endif

namespace gbxdk {
namespace {

#ifdef __SWITCH2__
constexpr u32 k_dw = 3840, k_dh = 2160;  // the swapchain's pictures
#else
constexpr u32 k_dw = 1920, k_dh = 1080;
#endif
constexpr u32 k_pw = k_most_w, k_ph = k_most_h;  // a picture's texture (a corner of it is used; the shaders know this size)
constexpr int k_slots = 3;             // frames whose memory the GPU may still be reading
constexpr int k_swaps = 3;             // the display's images, at most (pace)
constexpr u32 k_cmd_slice = 64u << 10, k_code_size = 64u << 10, k_pic_bytes = k_pw * k_ph * 4;
constexpr u32 k_mem = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
#ifdef GBX_DRAKO  // (commands kept out of the GPU's cache, as drako3d keeps its own)
constexpr u32 k_cmd_flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
#else
constexpr u32 k_cmd_flags = k_mem;
#endif
// descriptors: each one's two last pictures, what is laid over them and the picture around them; nearest, linear
constexpr u32 k_over = k_panes * 2, k_around = k_over + 1, k_images = k_around + 1, k_samplers = 2;
constexpr u32 k_whole = k_panes, k_quads = k_panes + 1, k_vtx = k_quads * 4;  // each one's strip, and the one of the whole display

struct Vtx {
    float pos_uv[4], size[4], look[4];
};
struct Image {
    DkMemBlock mem{};
    DkImage img;
};
struct State {
    DkDevice dev{};
    DkQueue queue{};
    DkCmdBuf cmd{};
    DkSwapchain chain{};
    DkMemBlock cmd_mem{}, code_mem{}, desc_mem{}, pic_mem{}, vtx_mem{}, over_mem{}, around_mem{}, time_mem{};
    Image swap[k_swaps], pic[k_panes][2], over, around;
    DkShader vsh, fsh, ofsh;
    struct Own {
        DkMemBlock mem{};
        DkShader sh;
        bool ok = false;
    };
    std::map<const u8 *, Own> own;  // the filters', by their .dksh
    u32 code_at = 0, frames = 0, over_version = 0, around_version = 0;
    int now = 0;  // which of each two is the present one
    DkFence fence[k_slots];
    bool fence_on[k_slots] = {}, failed = false;
    u32 w = 0, h = 0;  // the display's size
    int errors = 0;
    NWindow *win = nullptr;
    int swaps = 2;                   // the display's images in use
    bool more = false, no_more = false;  // one more is wanted; there is no memory for it
    u64 gpu_ns = 0, game_ns = 0, all_ns = 0;  // the GPU's time on the last pictures, on them without the menu, and on all of them
    u32 gpu_n = 0, all_n = 0;
    u32 lines = 0;                   // the display's own; w and h can be less of them (fewer)
    float cost = 0;                  // measured()
    int fewer = 0, unsure = 0;       // how many sixths less; times still to come of pictures drawn otherwise
    u32 look = 0;                    // what that was found for
    u64 left = 0, cpu_ns = 0;        // when the last picture was handed over; the time the program took for the ones after
    u32 cpu_n = 0;
};
State *g;

void on_error(void *, const char *context, DkResult result, const char *message) {
    if (!g) return;
    if (g->errors++ < 12) fprintf(stderr, "[dk] %s %d in %s: %s\n", result == DkResult_Success ? "a warning," : "error", (int)result, context ? context : "?",
                                  message ? message : "");
    if (result != DkResult_Success) g->failed = true;
}
u32 align_up(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }
DkMemBlock block(u32 size, u32 flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, g->dev, align_up(size, DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}
bool make_image(Image &im, u32 w, u32 h, u32 flags) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, g->dev);
    lm.flags = flags, lm.format = DkImageFormat_RGBA8_Unorm, lm.dimensions[0] = w, lm.dimensions[1] = h;
    DkImageLayout l;
    dkImageLayoutInitialize(&l, &lm);
    im.mem = block(align_up((u32)dkImageLayoutGetSize(&l), std::max<u32>(dkImageLayoutGetAlignment(&l), 0x1000)), DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!im.mem) return false;
    dkImageInitialize(&im.img, &l, im.mem, 0);
    return true;
}
bool load_shader(DkShader &sh, const u8 *data, u32 size, DkMemBlock mem, u32 &at, u32 room) {  // a .dksh: its control section, then its code
    struct {
        u32 magic, header_size, control_size, code_size, programs_off, num_programs;
    } hd;
    if (size < sizeof hd) return false;
    memcpy(&hd, data, sizeof hd);
    const u32 need = align_up(hd.code_size, DK_SHADER_CODE_ALIGNMENT);
    if (hd.magic != 0x48534b44u || (u64)hd.control_size + hd.code_size > size || at + need + DK_SHADER_CODE_UNUSABLE_SIZE > room) return false;
    memcpy((u8 *)dkMemBlockGetCpuAddr(mem) + at, data + hd.control_size, hd.code_size);
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, mem, at);
    sm.control = data;
    dkShaderInitialize(&sh, &sm);
    at += need;
    return dkShaderIsValid(&sh);
}
bool load_shader(DkShader &sh, const u8 *data, u32 size) { return load_shader(sh, data, size, g->code_mem, g->code_at, k_code_size); }
const DkShader &filter_shader(const Code &f) {
    if (!f.dksh) return g->fsh;
    State::Own &o = g->own[f.dksh];
    if (!o.mem) {
        const u32 room = align_up(f.size + DK_SHADER_CODE_UNUSABLE_SIZE + 256, DK_MEMBLOCK_ALIGNMENT);
        u32 at = 0;
        o.mem = block(room, k_mem | DkMemBlockFlags_Code);
        o.ok = o.mem && load_shader(o.sh, f.dksh, f.size, o.mem, at, room);
        if (!o.ok) fprintf(stderr, "[dk] the filter couldn't be loaded\n");
    }
    return o.ok ? o.sh : g->fsh;
}
DkImageDescriptor *images() { return (DkImageDescriptor *)dkMemBlockGetCpuAddr(g->desc_mem); }

void copy_in(Image &im, DkMemBlock from, u32 slice, int si, const u32 *px, u32 w, u32 h) {
    memcpy((u8 *)dkMemBlockGetCpuAddr(from) + (size_t)si * slice, px, (size_t)w * h * 4);
    DkImageView v;
    dkImageViewDefaults(&v, &im.img);
    const DkCopyBuf src{dkMemBlockGetGpuAddr(from) + (u64)si * slice, w * 4, h};
    const DkImageRect r{0, 0, 0, w, h, 1};
    dkCmdBufCopyBufferToImage(g->cmd, &src, &v, &r, 0);
}

bool make_chain() {
    const DkImage *im[k_swaps];
    for (int i = 0; i < g->swaps; i++) im[i] = &g->swap[i].img;
    DkSwapchainMaker sm;
    dkSwapchainMakerDefaults(&sm, g->dev, g->win, im, (u32)g->swaps);
    g->chain = dkSwapchainCreate(&sm);
    if (!g->chain) return false;
    dkSwapchainSetSwapInterval(g->chain, 1);
    if (g->h) dkSwapchainSetCrop(g->chain, 0, 0, g->w, g->h);
    return true;
}
constexpr u32 k_shown = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine | DkImageFlags_UsagePresent;

// With two images for the display the GPU can't begin a picture until the last one is on it, so a filter that takes it close to a whole
// refresh misses every other one: 30 pictures a second. A third lets it begin at once, and shows each picture a refresh later: only from
// when it is needed, and then until the game is closed. And a filter that takes longer than a refresh is drawn with fewer lines, which the
// display makes larger, until another one is chosen. ns: the GPU's time on a picture.
constexpr int k_fewest = 2;
void pace(u64 ns, u64 no_menu) {
    g->all_ns += ns, g->all_n++;
    if (g->unsure) {
        g->unsure--;
        return;
    }
    g->gpu_ns += ns, g->game_ns += no_menu, g->gpu_n++;
    if (g->gpu_n < 20) return;
    const u64 one = g->gpu_ns / g->gpu_n;
    g->cost = (float)((double)g->game_ns / g->gpu_n / 1e6), g->gpu_ns = g->game_ns = 0, g->gpu_n = 0;
    if (one > 10000000 && g->swaps < k_swaps && !g->no_more) g->more = true;
    else if (one > 15500000 && g->fewer < k_fewest) g->fewer++;
}
// And the third image too when the program itself takes most of a refresh (several players): one that takes a little longer than a whole
// one is then not seen. ns: from a picture handed over to the next one here.
void pace_cpu(u64 ns) {
    if (ns > 50000000) return;  // (it was elsewhere)
    g->cpu_ns += ns;
    if (++g->cpu_n < 60) return;
    if (g->cpu_ns / g->cpu_n > 11500000 && g->swaps < k_swaps && !g->no_more) g->more = true;
    g->cpu_ns = 0, g->cpu_n = 0;
}
void size_step(const Look &k, int n) {
    const u32 look = (u32)k.filter | (u32)k.size << 12 | (u32)k.layout << 16 | (u32)n << 20 | (u32)(k.around.px != nullptr) << 24;
    if (look != g->look) g->look = look, g->fewer = 0, g->unsure = k_slots, g->gpu_ns = g->game_ns = 0, g->gpu_n = 0, g->cost = 0;
    const u32 h = std::max(g->lines * (u32)(6 - g->fewer) / 6, std::min(g->lines, 540u)) & ~7u, w = h * 16 / 9;
    if (h == g->h) return;
    g->w = w, g->h = h, g->unsure = k_slots;
    dkSwapchainSetCrop(g->chain, 0, 0, w, h);
    fprintf(stderr, "[dk] drawn at %ux%u\n", w, h);
}
void one_more() {
    g->more = false;
    if (g->swaps == k_swaps || g->no_more) return;
    dkQueueWaitIdle(g->queue);
    Image &im = g->swap[g->swaps];
    if (!im.mem && !make_image(im, k_dw, k_dh, k_shown)) {
        g->no_more = true, g->failed = false;
        return;
    }
    dkSwapchainDestroy(g->chain);
    g->swaps++;
    if (!make_chain()) {
        g->swaps--, g->no_more = true, g->failed = false;
        if (!make_chain()) g->failed = true;
    }
    fprintf(stderr, "[dk] %d images for the display\n", g->swaps);
}
}  // namespace

bool open(NWindow *win) {
    if (g) return true;
    g = new State;
    g->win = win;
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
        g->code_mem = block(k_code_size, k_mem | DkMemBlockFlags_Code);
        g->desc_mem = block(k_images * sizeof(DkImageDescriptor) + k_samplers * sizeof(DkSamplerDescriptor), k_mem);
        g->pic_mem = block(k_slots * k_panes * k_pic_bytes, k_mem);
        g->vtx_mem = block(k_slots * k_vtx * sizeof(Vtx), k_mem);
        g->over_mem = block(k_slots * k_w * k_h * 4, k_mem);
        g->time_mem = block(k_slots * 64, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached);
        if (g->time_mem) memset(dkMemBlockGetCpuAddr(g->time_mem), 0, k_slots * 64);
        ok = g->queue && g->cmd && g->cmd_mem && g->code_mem && g->desc_mem && g->pic_mem && g->vtx_mem && g->over_mem && g->time_mem;
    }
    ok = ok && load_shader(g->vsh, gbx_screen_vsh, gbx_screen_vsh_size) && load_shader(g->fsh, gbx_screen_fsh, gbx_screen_fsh_size) &&
         load_shader(g->ofsh, gbx_over_fsh, gbx_over_fsh_size);
    ok = ok && make_image(g->swap[0], k_dw, k_dh, k_shown) && make_image(g->swap[1], k_dw, k_dh, k_shown) &&
         make_image(g->over, k_w, k_h, DkImageFlags_Usage2DEngine) && make_image(g->around, k_w, k_h, DkImageFlags_Usage2DEngine);
    for (auto &two : g->pic)
        for (Image &im : two) ok = ok && make_image(im, k_pw, k_ph, DkImageFlags_Usage2DEngine);
    if (ok) {
        for (u32 i = 0; i < k_images; i++) {
            DkImageView v;
            dkImageViewDefaults(&v, i < k_over ? &g->pic[i / 2][i & 1].img : i == k_over ? &g->over.img : &g->around.img);
            dkImageDescriptorInitialize(&images()[i], &v, false, false);
        }
        for (u32 i = 0; i < k_samplers; i++) {
            DkSampler s;
            dkSamplerDefaults(&s);
            s.minFilter = s.magFilter = i ? DkFilter_Linear : DkFilter_Nearest;
            s.wrapMode[0] = s.wrapMode[1] = DkWrapMode_ClampToEdge;
            dkSamplerDescriptorInitialize(&((DkSamplerDescriptor *)(images() + k_images))[i], &s);
        }
        ok = make_chain();
    }
    if (!ok || g->failed) {
        fprintf(stderr, "[dk] the GPU couldn't be set up\n");
        close();
        return false;
    }
    return true;
}

namespace {
struct Rect {
    float x, y, w, h;
};
// the part each of n pictures has of W x H
Rect part_of(const Look &k, const Pane &p, int i, int n, float W, float H) {
    const float gap = n > 1 ? H / 180 : 0, hw = (W - gap) / 2, hh = (H - gap) / 2;
    if (n < 2) return {0, 0, W, H};
    if (n == 2) {
        const float beside = std::min(hw / p.w, H / p.h), above = std::min(W / p.w, hh / p.h);
        if (k.layout == LAYOUT_AUTO ? beside >= above : k.layout == LAYOUT_BESIDE) return {i * (hw + gap), 0, hw, H};
        return {0, i * (hh + gap), W, hh};
    }
    if (n == 3 && i == 2) return {(W - hw) / 2, hh + gap, hw, hh};
    return {(i & 1) * (hw + gap), (i >> 1) * (hh + gap), hw, hh};
}
// and of the display: all of it, or the hole of the picture around them; one each if it has as many
Rect part(const Look &k, const Pane &p, int i, int n, float W, float H) {
    const Around &a = k.around;
    if (!a.px || !a.holes) return part_of(k, p, i, n, W, H);
    const bool each = n > 1 && a.holes >= n;
    const Box &b = a.hole[each ? i : 0];
    const float s = W / k_w;
    Rect r = part_of(k, p, each ? 0 : i, each ? 1 : n, b.w * s, b.h * s);
    r.x += b.x * s, r.y += b.y * s;
    return r;
}
// how large each of its pixels is there
void scale(int size, const Pane &p, const Rect &r, float *sx, float *sy) {
    const float fit = std::min(r.w / p.w, r.h / p.h), fill = std::max(r.w / p.w, r.h / p.h);
    *sx = *sy = fit;
    switch (size) {
    case SIZE_WHOLE:
        if (fit >= 1) *sx = *sy = (float)(int)(fit + 0.001f);
        break;
    case SIZE_WHOLE_MORE: *sx = *sy = (float)(int)(fit + 0.999f); break;
    case SIZE_FILL: *sx = *sy = fill; break;
    case SIZE_2X: case SIZE_3X: case SIZE_4X: *sx = *sy = std::min(fit, (float)(size - SIZE_2X + 2)); break;
    }
}
// as large as fits, in the hole of a picture that goes over it: the hole is covered, if little of the game is hidden
bool covers(const Look &k, const Pane &p, const Rect &r) {
    return k.around.px && k.around.front && k.around.holes && k.size == SIZE_FULL && std::max(r.w / p.w, r.h / p.h) <= std::min(r.w / p.w, r.h / p.h) * 1.12f;
}
}  // namespace

float measured() { return g ? g->cost : 0; }
bool frame(const Look &k, const Pane *panes, int n, const u32 *over, u32 over_version) {
    if (!g || g->failed) return false;
    const int si = (int)(g->frames % k_slots);
    if (g->left) pace_cpu(armTicksToNs(armGetSystemTick() - g->left));
    const u32 ti = (u32)si * 64;
    if (g->fence_on[si]) {
        dkFenceWait(&g->fence[si], -1);
        u64 at[3];  // (the clock as its commands began and ended, and before the menu)
        for (int i = 0; i < 3; i++) memcpy(&at[i], (u8 *)dkMemBlockGetCpuAddr(g->time_mem) + ti + i * 16 + 8, 8);
        if (at[0] && at[1] > at[0] && at[2] >= at[0] && dkTimestampToNs(at[1] - at[0]) < 1000000000ull) pace(dkTimestampToNs(at[1] - at[0]), dkTimestampToNs(at[2] - at[0]));
    }
    if (g->more) one_more();
    if (g->failed) return false;
    if (g->frames % 30 == 0) {
        s32 dw = 0, dh = 0;
        output::display(&dw, &dh);
        const u32 lines = (u32)std::clamp(dh, 720, (s32)k_dh);
        if (lines != g->lines) fprintf(stderr, "[dk] the display has %dx%d\n", (int)dw, (int)dh), g->lines = lines, g->look = ~0u;
    }
    size_step(k, n);
    const float W = (float)g->w, H = (float)g->h;
    DkCmdBuf cmd = g->cmd;
    dkCmdBufClear(cmd);
    dkCmdBufAddMemory(cmd, g->cmd_mem, (u32)si * k_cmd_slice, k_cmd_slice);
    dkCmdBufBarrier(cmd, DkBarrier_Full, 0);  // (the last picture drawn before this one's time begins)
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, dkMemBlockGetGpuAddr(g->time_mem) + ti);
    const DkGpuAddr desc = dkMemBlockGetGpuAddr(g->desc_mem);
    dkCmdBufBindImageDescriptorSet(cmd, desc, k_images);
    dkCmdBufBindSamplerDescriptorSet(cmd, desc + k_images * sizeof(DkImageDescriptor), k_samplers);
    n = std::clamp(n, 0, k_panes);
    if (n) g->now ^= 1;
    for (int i = 0; i < n; i++) copy_in(g->pic[i][g->now], g->pic_mem, k_pic_bytes, si * k_panes + i, panes[i].px, (u32)panes[i].w, (u32)panes[i].h);
    if (over && over_version != g->over_version) copy_in(g->over, g->over_mem, k_w * k_h * 4, si, over, k_w, k_h), g->over_version = over_version;
    const Around &ar = k.around;
    if (ar.px && ar.version != g->around_version) {  // (seldom: the GPU has nothing of the last one left to do)
        dkQueueWaitIdle(g->queue);
        if (!g->around_mem) g->around_mem = block(k_w * k_h * 4, k_mem);
        if (g->around_mem) copy_in(g->around, g->around_mem, 0, 0, ar.px, k_w, k_h);
        g->around_version = ar.version;
    }
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);

    // where each goes: a strip each (top left, top right, bottom left, bottom right), then what is laid over
    const Code f = filter_code(k.filter);
    const int plain = k.filter == filters::WHOLE ? 0 : k.filter == filters::SMOOTH ? 2 : 1;  // (as the shader knows them)
    Vtx *vt = (Vtx *)dkMemBlockGetCpuAddr(g->vtx_mem) + si * k_vtx;
    DkScissor cut[k_panes];
    for (int q = 0; q <= n; q++) {
        float x0 = 0, y0 = 0, w = W, h = H, sx = 1, sy = 1;
        if (q < n) {
            Pane p = panes[q];  // (as wide as it is shown, by its height)
            if (k.shape > 0) p.w = (int)(p.h * k.shape + 0.5f);
            const Rect r = part(k, p, q, n, W, H);
            scale(covers(k, p, r) ? (int)SIZE_FILL : k.size, p, r, &sx, &sy);
            sx *= (float)p.w / panes[q].w;
            w = panes[q].w * sx, h = panes[q].h * sy;
            x0 = (float)(int)(r.x + (r.w - w) / 2 + 4096) - 4096, y0 = (float)(int)(r.y + (r.h - h) / 2 + 4096) - 4096;
            // (under a picture, a little more than its hole: the edge of the hole may be half seen through)
            const float more = ar.px && ar.front && ar.holes ? 4 * W / k_w : 0;
            const float cx = std::max(r.x - more, 0.0f), cy = std::max(r.y - more, 0.0f);
            cut[q] = {(u32)cx, (u32)cy, (u32)(std::min(r.x + r.w + more, W) - cx), (u32)(std::min(r.y + r.h + more, H) - cy)};
        }
        for (int i = 0; i < 4; i++) {
            const float u = (float)(i & 1), v = (float)(i >> 1);
            Vtx &t = vt[(q < n ? q : (int)k_whole) * 4 + i];
            t = {{(x0 + u * w) / W * 2 - 1, 1 - (y0 + v * h) / H * 2, u, v}, {q < n ? (float)panes[q].w : 0, q < n ? (float)panes[q].h : 0, sx, sy}, {(float)plain, k.before, k.grid, (float)(g->frames & 0xffff)}};
        }
    }
    const int image = dkQueueAcquireImage(g->queue, g->chain);  // (waits for the display)
    if (image < 0 || image >= g->swaps || g->failed) return g->failed = true, false;
    DkImageView target;
    dkImageViewDefaults(&target, &g->swap[image].img);
    dkCmdBufBindRenderTarget(cmd, &target, nullptr);
    const DkViewport all{0, 0, W, H, 0, 1};
    const DkScissor all_s{0, 0, g->w, g->h};
    dkCmdBufSetViewports(cmd, 0, &all, 1);
    dkCmdBufSetScissors(cmd, 0, &all_s, 1);  // (the clear too stays inside it)
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0, 0, 0, 1);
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
    DkColorState cs;
    dkColorStateDefaults(&cs);
    dkColorStateSetBlendEnable(&cs, 0, true);
    dkCmdBufBindColorState(cmd, &cs);
    DkBlendState bs;
    dkBlendStateDefaults(&bs);
    bs.srcColorBlendFactor = bs.srcAlphaBlendFactor = DkBlendFactor_SrcAlpha;
    bs.dstColorBlendFactor = bs.dstAlphaBlendFactor = DkBlendFactor_InvSrcAlpha;
    dkCmdBufBindBlendState(cmd, 0, &bs);
    const DkVtxAttribState attr[3] = {{0, 0, offsetof(Vtx, pos_uv), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(Vtx, size), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(Vtx, look), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0}};
    dkCmdBufBindVtxAttribState(cmd, attr, 3);
    const DkVtxBufferState buf{sizeof(Vtx), 0};
    dkCmdBufBindVtxBufferState(cmd, &buf, 1);
    dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(g->vtx_mem) + (u64)si * k_vtx * sizeof(Vtx), k_vtx * sizeof(Vtx));
    // one of the pictures of k_w x k_h, over all of the display
    const auto whole = [&](u32 image_at) {
        const DkShader *sh[2] = {&g->vsh, &g->ofsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(image_at, g->h % k_h ? 1 : 0));
        dkCmdBufDraw(cmd, DkPrimitive_TriangleStrip, 4, 1, k_whole * 4, 0);
    };
    if (ar.px && !ar.front) whole(k_around);
    if (n) {
        const DkShader *sh[2] = {&g->vsh, &filter_shader(f)};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
        const u32 linear = f.dksh || plain;
        for (int i = 0; i < n; i++) {
            dkCmdBufSetScissors(cmd, 0, &cut[i], 1);
            dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle((u32)(i * 2 + g->now), linear));
            dkCmdBufBindTexture(cmd, DkStage_Fragment, 1, dkMakeTextureHandle((u32)(i * 2 + (g->now ^ 1)), linear));
            dkCmdBufDraw(cmd, DkPrimitive_TriangleStrip, 4, 1, (u32)i * 4, 0);
        }
        dkCmdBufSetScissors(cmd, 0, &all_s, 1);
    }
    if (ar.px && ar.front) whole(k_around);
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, dkMemBlockGetGpuAddr(g->time_mem) + ti + 32);
    if (over) whole(k_over);
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, dkMemBlockGetGpuAddr(g->time_mem) + ti + 16);
    dkCmdBufSignalFence(cmd, &g->fence[si], false);
    g->fence_on[si] = true;
    dkQueueSubmitCommands(g->queue, dkCmdBufFinishList(cmd));
    dkQueuePresentImage(g->queue, g->chain, image);
    g->left = armGetSystemTick();
    g->frames++;
    if (dkQueueIsInErrorState(g->queue)) fprintf(stderr, "[dk] the GPU's queue is in its error state\n"), g->failed = true;
    return !g->failed;
}

void close() {
    if (!g) return;
    if (g->all_n) fprintf(stderr, "[dk] the GPU: %.1f ms a picture, %d images for the display\n", (double)g->all_ns / g->all_n / 1e6, g->swaps);
    if (g->queue) dkQueueWaitIdle(g->queue), dkQueueDestroy(g->queue);
    if (g->cmd) dkCmdBufDestroy(g->cmd);
    if (g->chain) dkSwapchainDestroy(g->chain);
    for (auto &two : g->pic)
        for (Image &im : two)
            if (im.mem) dkMemBlockDestroy(im.mem);
    for (Image *im : {&g->swap[0], &g->swap[1], &g->swap[2], &g->over, &g->around})
        if (im->mem) dkMemBlockDestroy(im->mem);
    for (auto &[at, o] : g->own)
        if (o.mem) dkMemBlockDestroy(o.mem);
    for (DkMemBlock m : {g->cmd_mem, g->code_mem, g->desc_mem, g->pic_mem, g->vtx_mem, g->over_mem, g->around_mem, g->time_mem})
        if (m) dkMemBlockDestroy(m);
    if (g->dev) dkDeviceDestroy(g->dev);
#ifdef GBX_DRAKO
    drako3d_lib_exit();  // (it keeps the GPU's session until exit()'s handlers: without this the next program gets no window)
#endif
    delete g;
    g = nullptr;
}

}  // namespace gbxdk
