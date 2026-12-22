// The DS's screens put in the picture by the GPU, and its 3D drawn again larger (present_dk.h). deko3d's conventions: clip y +1
// is a picture's top row, clip z 0 to 1, a texture's first row is v 0. What deko3d 0.5.0 gets wrong (port/switch/banner_dk.cpp)
// isn't reached here: no index buffers, and the blends' alpha factors are the colour's own.
#include "present_dk.h"

#include <deko3d.h>

#include <algorithm>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <unordered_map>
#include <vector>

// the build's compiled shaders (build_ds.py: uam, from shaders/*.glsl)
extern "C" {
extern const u8 ds_screen_vsh[], ds_screen_fsh[], ds_poly_vsh[], ds_poly_fsh[], ds_overlay_fsh[];
extern const u32 ds_screen_vsh_size, ds_screen_fsh_size, ds_poly_vsh_size, ds_poly_fsh_size, ds_overlay_fsh_size;
}

namespace dsdk {
namespace {

constexpr u32 k_w = 1280, k_h = 720, k_sw = 256, k_sh = 192;
constexpr u32 k_scale = 4;  // the 3D picture at first: 1024x768 (set_scale changes it: 1 to 6 times the DS's)
constexpr int k_slots = 3;  // frames whose memory (commands, vertices, pixels, textures) the GPU may still be reading
constexpr u32 k_cmd_slice = 256u << 10;
constexpr u32 k_code_size = 128u << 10;
constexpr int k_max_quads = 8;
constexpr u32 k_screen_bytes = k_sw * k_sh * 4;
constexpr u32 k_cache = 1024;                  // textures kept decoded, from frame to frame
constexpr u32 k_stage_bytes = 6u << 20;        // the texels of the textures new in a frame
constexpr u32 k_max_pv = 2048 * 8 * 3;         // the polygons' corners, as triangles
constexpr u32 k_ubo = 768;                     // the engine's block (toon table, alpha test), to the alignment
constexpr u32 k_cpu_gpu = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
// Command memory on the Switch 2 is kept out of the GPU's cache, as drako3d keeps its own ring: OunceWakerHD (6520a45) and
// Dusklight-NX2 report the queue faulting within a few frames with it cached.
#ifdef DS_DRAKO
constexpr u32 k_cmd_flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuUncached;
#else
constexpr u32 k_cmd_flags = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
#endif
// descriptors: 0 and 1 the screens, 2 the larger 3D, 3 and 4 the screens' mixes (aux), 5 the overlay, then the kept textures;
// samplers: 0 nearest, 1 linear, 2-10 the DS's wraps
constexpr u32 k_overlay = 5;
constexpr u32 k_tex0 = 6;
constexpr u32 k_images = k_tex0 + k_cache, k_samplers = 11;

u32 align_up(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }

struct Vtx {
    float pos_uv[4];
    float alpha_hi[2];
};
struct PVtx {
    float pos[4], color[4], uv_mode[4];
};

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

struct State {
    DkDevice dev{};
    DkQueue queue{};
    DkCmdBuf cmd{};
    DkSwapchain swapchain{};
    DkMemBlock cmd_mem{}, code_mem{}, desc_mem{}, upload_mem{}, vtx_mem{}, pvtx_mem{}, ubo_mem{}, stage_mem{}, ov_mem{}, report_mem{};
    u32 code_at = 0;
    Image swap[2], screen[2], aux[2], hi, hi_depth, ov;
    DkShader vsh, fsh, pvsh, pfsh, ofsh;
    u32 scale = k_scale, want_scale = k_scale;  // the 3D picture's, and the one asked for (taken at the next frame)
    u32 ov_version = 0;                         // the overlay's pixels last copied
    bool reported[k_slots] = {};                // the slot's GPU times were asked for
    Stats stats;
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
u32 hw() { return k_sw * g->scale; }
u32 hh() { return k_sh * g->scale; }
DkSamplerDescriptor *sampler_desc() { return (DkSamplerDescriptor *)(image_desc() + k_images); }

#ifdef DS_DRAKO
}  // namespace
}  // namespace dsdk
extern "C" void drako3d_lib_exit();  // (third_party/drako3d, source/ampere/dk_device.cpp)
namespace dsdk {
namespace {
#endif
void close_all() {
    if (!g) return;
    if (g->queue) dkQueueWaitIdle(g->queue);
    if (g->queue) dkQueueDestroy(g->queue);
    if (g->cmd) dkCmdBufDestroy(g->cmd);
    if (g->swapchain) dkSwapchainDestroy(g->swapchain);
    for (Image *im : {&g->swap[0], &g->swap[1], &g->screen[0], &g->screen[1], &g->aux[0], &g->aux[1], &g->hi, &g->hi_depth, &g->ov})
        if (im->mem) dkMemBlockDestroy(im->mem);
    for (CachedTex &c : g->cache)
        if (c.im.mem) dkMemBlockDestroy(c.im.mem);
    for (DkMemBlock m : {g->cmd_mem, g->code_mem, g->desc_mem, g->upload_mem, g->vtx_mem, g->pvtx_mem, g->ubo_mem, g->stage_mem, g->ov_mem,
                         g->report_mem})
        if (m) dkMemBlockDestroy(m);
    if (g->dev) dkDeviceDestroy(g->dev);
#ifdef DS_DRAKO
    drako3d_lib_exit();  // (drako3d keeps the GPU's session until exit()'s handlers: without this the next program gets no window)
#endif
    delete g;
    g = nullptr;
}

// ---------------------------------------------------------------- the DS's textures (as gpu3d.cpp's texel reads them)
// the bytes [at, at + len) of a memory that wraps at mask + 1, hashed
u64 hash_bytes(u64 h, const u8 *mem, u32 mask, u32 at, u32 len) {
    u32 i = 0;
    for (; i + 8 <= len; i += 8) {
        const u32 a = (at + i) & mask;
        u64 v;
        if (a + 8 <= mask + 1) {
            memcpy(&v, mem + a, 8);
        } else {
            v = 0;
            for (int k = 0; k < 8; k++) v |= (u64)mem[(a + k) & mask] << (8 * k);
        }
        h = (h ^ v) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < len; i++) h = (h ^ mem[(at + i) & mask]) * 0x100000001b3ull;
    return h;
}

// what a texture's look depends on: its texels' bytes and the palette colours they can use
u64 content_hash(const ds::Frame3D &f, u32 tex, u32 pltt, u32 w, u32 h) {
    const int fmt = (tex >> 26) & 7;
    const u32 base = (tex & 0xffff) << 3, pbase = pltt << 4;
    static const u8 k_bits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
    u64 sum = hash_bytes(0xcbf29ce484222325ull, f.tex, 0x7ffff, base, w * h * k_bits[fmt] / 8);
    switch (fmt) {
    case 1: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 32 * 2);
    case 2: return hash_bytes(sum, f.pal, 0x1ffff, pltt << 3, 4 * 2);
    case 3: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 16 * 2);
    case 4: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 256 * 2);
    case 6: return hash_bytes(sum, f.pal, 0x1ffff, pbase, 8 * 2);
    case 5: {  // (each 4x4 block's palette word, and the colours the words reach)
        u32 ia = ((base & 0x1ffff) >> 1) + 0x20000;
        if ((base >> 17) == 2) ia += 0x10000;
        const u32 blocks = (w / 4) * (h / 4);
        sum = hash_bytes(sum, f.tex, 0x7ffff, ia, blocks * 2);
        u32 top = 0;
        for (u32 b = 0; b < blocks; b++) {
            const u8 *q = f.tex + ((ia + b * 2) & 0x7ffff);
            top = std::max<u32>(top, (u32)((q[0] | q[1] << 8) & 0x3fff));
        }
        return hash_bytes(sum, f.pal, 0x1ffff, pbase, top * 4 + 8);
    }
    default: return sum;
    }
}

u32 to_rgba8(u32 tx) {
    const u32 r = tx & 31, gg = (tx >> 5) & 31, b = (tx >> 10) & 31, a = (tx >> 16) & 31;
    return (a * 255 / 31) << 24 | (b << 3 | b >> 2) << 16 | (gg << 3 | gg >> 2) << 8 | (r << 3 | r >> 2);
}

}  // namespace

bool open(NWindow *win) {
    if (g) return true;
    g = new State;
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
        g->upload_mem = block(k_slots * 4 * k_screen_bytes, k_cpu_gpu);
        g->vtx_mem = block(k_slots * (k_max_quads + 1) * 4 * sizeof(Vtx), k_cpu_gpu);  // (the quads, and the overlay's)
        g->pvtx_mem = block(k_slots * k_max_pv * sizeof(PVtx), k_cpu_gpu);
        g->ubo_mem = block(k_slots * k_ubo, k_cpu_gpu);
        g->stage_mem = block(k_slots * k_stage_bytes, k_cpu_gpu);
        g->ov_mem = block(k_slots * k_w * k_h * 4, k_cpu_gpu);
        g->report_mem = block(k_slots * 64, k_cpu_gpu);
        ok = g->queue && g->cmd && g->cmd_mem && g->code_mem && g->desc_mem && g->upload_mem && g->vtx_mem && g->pvtx_mem && g->ubo_mem &&
             g->stage_mem && g->ov_mem && g->report_mem;
    }
    ok = ok && load_shader(g->vsh, ds_screen_vsh, ds_screen_vsh_size, DkStage_Vertex) &&
         load_shader(g->fsh, ds_screen_fsh, ds_screen_fsh_size, DkStage_Fragment) &&
         load_shader(g->pvsh, ds_poly_vsh, ds_poly_vsh_size, DkStage_Vertex) &&
         load_shader(g->pfsh, ds_poly_fsh, ds_poly_fsh_size, DkStage_Fragment) &&
         load_shader(g->ofsh, ds_overlay_fsh, ds_overlay_fsh_size, DkStage_Fragment);
    const u32 target = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
    ok = ok && make_image(g->swap[0], k_w, k_h, target | DkImageFlags_UsagePresent) &&
         make_image(g->swap[1], k_w, k_h, target | DkImageFlags_UsagePresent) &&
         make_image(g->screen[0], k_sw, k_sh, DkImageFlags_Usage2DEngine) && make_image(g->screen[1], k_sw, k_sh, DkImageFlags_Usage2DEngine) &&
         make_image(g->aux[0], k_sw, k_sh, DkImageFlags_Usage2DEngine) && make_image(g->aux[1], k_sw, k_sh, DkImageFlags_Usage2DEngine) &&
         make_image(g->hi, hw(), hh(), target) && make_image(g->hi_depth, hw(), hh(), DkImageFlags_UsageRender, DkImageFormat_Z24S8) &&
         make_image(g->ov, k_w, k_h, DkImageFlags_Usage2DEngine);
    if (ok) {
        memset(dkMemBlockGetCpuAddr(g->desc_mem), 0, dkMemBlockGetSize(g->desc_mem));
        const Image *fixed[6] = {&g->screen[0], &g->screen[1], &g->hi, &g->aux[0], &g->aux[1], &g->ov};
        for (int i = 0; i < 6; i++) {
            DkImageView v;
            dkImageViewDefaults(&v, &fixed[i]->img);
            dkImageDescriptorInitialize(&image_desc()[i], &v, false, false);
        }
        static const DkWrapMode k_wrap[3] = {DkWrapMode_ClampToEdge, DkWrapMode_Repeat, DkWrapMode_MirroredRepeat};
        for (u32 i = 0; i < k_samplers; i++) {
            DkSampler s;
            dkSamplerDefaults(&s);
            s.minFilter = s.magFilter = i == 1 ? DkFilter_Linear : DkFilter_Nearest;  // (the DS's pixels and texels: nearest)
            s.wrapMode[0] = s.wrapMode[1] = DkWrapMode_ClampToEdge;
            if (i >= 2) s.wrapMode[0] = k_wrap[(i - 2) / 3], s.wrapMode[1] = k_wrap[(i - 2) % 3];
            dkSamplerDescriptorInitialize(&sampler_desc()[i], &s);
        }
        const DkImage *imgs[2] = {&g->swap[0].img, &g->swap[1].img};
        DkSwapchainMaker sm;
        dkSwapchainMakerDefaults(&sm, g->dev, win, imgs, 2);
        g->swapchain = dkSwapchainCreate(&sm);
        ok = g->swapchain != nullptr;
        if (ok) dkSwapchainSetSwapInterval(g->swapchain, 1);
    }
    if (!ok || g->failed) {
        fprintf(stderr, "[dk] the GPU couldn't be set up: the CPU scales the screens\n");
        close_all();
        return false;
    }
    fprintf(stderr, "[dk] the screens are put in the picture by the GPU (deko3d), the 3D drawn at %ux%u\n", hw(), hh());
    return true;
}

namespace {

// The 3D picture drawn again, k_scale times larger, into g->hi: the polygons as the DS's rendering engine drew them (opaque ones
// first, then the translucent), their textures decoded from the picture's own texture memory. False: not drawn (too much).
bool draw_3d(DkCmdBuf cmd, int si, const ds::Frame3D &f) {
    u8 *stage = (u8 *)dkMemBlockGetCpuAddr(g->stage_mem) + (size_t)si * k_stage_bytes;
    const DkGpuAddr stage_gpu = dkMemBlockGetGpuAddr(g->stage_mem) + (u64)si * k_stage_bytes;
    u32 staged = 0;
    std::unordered_map<u64, u32> made;  // (the texture's parameters and palette: its descriptor, this frame)
    const bool tex_on = f.disp3d & 1, highlight = f.disp3d & 2, alpha_test = f.disp3d & 4, blending = f.disp3d & 8;
    const u32 now = g->frames;

    // a polygon's texture: its descriptor (0: none). Decoded once and kept while its bytes and palette stay the same.
    auto texture_of = [&](const ds::Poly3D &p) -> u32 {
        const int fmt = (p.tex >> 26) & 7;
        if (!tex_on || !fmt || !f.textured) return 0;
        const u32 params = p.tex & 0x1ff0ffffu;  // (not the wrap bits: the sampler's)
        const u64 key = (u64)params << 32 | (fmt == 7 ? 0 : p.pltt);
        auto it = made.find(key);
        if (it != made.end()) return it->second;
        const u32 w = 8u << ((p.tex >> 20) & 7), h = 8u << ((p.tex >> 23) & 7);
        const u64 sum = content_hash(f, params, p.pltt, w, h) ^ key * 0x9e3779b97f4a7c15ull;
        auto hit = g->tex_map.find(sum);
        if (hit != g->tex_map.end()) {
            g->cache[hit->second].last = now;
            g->tex_hits++;
            return made[key] = k_tex0 + hit->second;
        }
        if (staged + w * h * 4 > k_stage_bytes) return made[key] = 0;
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
            if (g->cache.size() >= k_cache) return made[key] = 0;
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
            return made[key] = 0;
        }
        c.live = true, c.sum = sum, c.last = now;
        g->tex_map[sum] = (u32)at;
        g->tex_decoded++;
        u32 *out = (u32 *)(stage + staged);
        for (u32 t = 0; t < h; t++)
            for (u32 s = 0; s < w; s++) out[t * w + s] = to_rgba8(ds::gpu3d_texel(f, p.tex, p.pltt, (int)s, (int)t));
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
    struct Run {
        u32 first, count, tex, sampler;
        bool translucent, write_depth, equal;
    };
    std::vector<Run> runs;
    PVtx *pv = (PVtx *)dkMemBlockGetCpuAddr(g->pvtx_mem) + (size_t)si * k_max_pv;
    u32 nv = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int k = 0; k < f.npolys; k++) {
            const ds::Poly3D &p = f.polys[k];
            if (p.translucent != (pass == 1)) continue;
            const int alpha = (p.attr >> 16) & 31;
            if (!alpha) continue;  // (wire frames: not yet)
            if (nv + (p.nv - 2) * 3u > k_max_pv) break;
            const u32 tex = texture_of(p);
            const u32 tw = 8u << ((p.tex >> 20) & 7), th = 8u << ((p.tex >> 23) & 7);
            auto kind = [](u32 rep, u32 flip) { return rep ? (flip ? 2u : 1u) : 0u; };
            const u32 sampler = 2 + kind((p.tex >> 16) & 1, (p.tex >> 18) & 1) * 3 + kind((p.tex >> 17) & 1, (p.tex >> 19) & 1);
            const Run r{nv, 0, tex, sampler, pass == 1, !p.translucent || ((p.attr >> 11) & 1), ((p.attr >> 14) & 1) != 0};
            if (runs.empty() || runs.back().tex != r.tex || runs.back().sampler != r.sampler || runs.back().translucent != r.translucent ||
                runs.back().write_depth != r.write_depth || runs.back().equal != r.equal)
                runs.push_back(r);
            const float mode = (float)((p.attr >> 4) & 3);
            for (int t = 1; t + 1 < p.nv; t++) {
                const int idx[3] = {0, t, t + 1};
                for (int c : idx) {
                    const float *v = p.v[c];
                    PVtx &o = pv[nv++];
                    const float w = v[3];
                    const float depth = f.wbuf ? (w > 0 ? w / (w + 1.0f) : 0.0f) : v[2] * 0.5f + 0.5f;
                    o.pos[0] = (v[0] / 128.0f - 1.0f) * w, o.pos[1] = (1.0f - v[1] / 96.0f) * w, o.pos[2] = depth * w, o.pos[3] = w;
                    o.color[0] = v[4], o.color[1] = v[5], o.color[2] = v[6], o.color[3] = (float)alpha;
                    o.uv_mode[0] = v[7] / (float)tw, o.uv_mode[1] = v[8] / (float)th, o.uv_mode[2] = mode, o.uv_mode[3] = tex ? 1.0f : 0.0f;
                }
            }
            runs.back().count = nv - runs.back().first;
        }
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors);

    // the engine's block: the toon table, the alpha test's reference, highlight
    float *ub = (float *)((u8 *)dkMemBlockGetCpuAddr(g->ubo_mem) + (size_t)si * k_ubo);
    for (int i = 0; i < 32; i++) {
        const u16 c = f.toon[i];
        ub[i * 4] = (float)(c & 31), ub[i * 4 + 1] = (float)((c >> 5) & 31), ub[i * 4 + 2] = (float)((c >> 10) & 31), ub[i * 4 + 3] = 0;
    }
    ub[128] = alpha_test ? (float)f.alpha_ref : -1.0f, ub[129] = highlight ? 1.0f : 0.0f, ub[130] = ub[131] = 0;

    DkImageView target, depth;
    dkImageViewDefaults(&target, &g->hi.img);
    dkImageViewDefaults(&depth, &g->hi_depth.img);
    dkCmdBufBindRenderTarget(cmd, &target, &depth);
    const DkViewport vp{0.0f, 0.0f, (float)hw(), (float)hh(), 0.0f, 1.0f};
    const DkScissor sc{0, 0, hw(), hh()};
    dkCmdBufSetViewports(cmd, 0, &vp, 1);
    dkCmdBufSetScissors(cmd, 0, &sc, 1);
    const u32 cc = f.clear_color;
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, (cc & 31) / 31.0f, ((cc >> 5) & 31) / 31.0f, ((cc >> 10) & 31) / 31.0f,
                            (f.clear_alpha & 31) / 31.0f);
    const float cd = f.wbuf ? 1.0f : ((f.clear_depth & 0x7fff) * 0x200 + 0x1ff) / (float)0xffffff;
    dkCmdBufClearDepthStencil(cmd, true, std::min(cd, 1.0f), 0xff, 0);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;  // (the DS's engine kept only the sides it draws)
    dkCmdBufBindRasterizerState(cmd, &rs);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(cmd, &cw);
    const DkShader *sh[2] = {&g->pvsh, &g->pfsh};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
    dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, dkMemBlockGetGpuAddr(g->ubo_mem) + (u64)si * k_ubo, k_ubo);
    const DkVtxAttribState attr[3] = {{0, 0, offsetof(PVtx, pos), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(PVtx, color), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(PVtx, uv_mode), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0}};
    dkCmdBufBindVtxAttribState(cmd, attr, 3);
    const DkVtxBufferState buf{sizeof(PVtx), 0};
    dkCmdBufBindVtxBufferState(cmd, &buf, 1);
    const u32 vbytes = k_max_pv * sizeof(PVtx);
    dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(g->pvtx_mem) + (u64)si * vbytes, vbytes);
    DkBlendState bs;
    dkBlendStateDefaults(&bs);
    bs.srcColorBlendFactor = bs.srcAlphaBlendFactor = DkBlendFactor_SrcAlpha;
    bs.dstColorBlendFactor = bs.dstAlphaBlendFactor = DkBlendFactor_InvSrcAlpha;
    dkCmdBufBindBlendState(cmd, 0, &bs);
    for (const Run &r : runs) {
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
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(r.tex ? r.tex : 0, r.sampler));
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, r.count, 1, r.first, 0);
    }
    dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
    return true;
}

}  // namespace

void set_scale(u32 s) {
    if (g) g->want_scale = std::clamp<u32>(s, 1, 6);
}
u32 scale() { return g ? g->scale : 0; }

Stats take_stats() {
    if (!g) return {};
    const Stats s = g->stats;
    g->stats = {};
    return s;
}

bool frame(const u32 (*screens)[256 * 192], const u32 (*aux)[256 * 192], const Quad *quads, int count, const ds::Frame3D *f3d,
           const u32 *overlay, u32 overlay_version) {
    if (!g || g->failed) return false;
    const int si = (int)(g->frames % k_slots);
    Slot &sl = g->slot[si];
    if (sl.fence_on) dkFenceWait(&sl.fence, -1);
    const u64 c0 = armGetSystemTick();
    count = std::min(count, k_max_quads);
    // the GPU's time on this slot's last frame (its timestamps: at the start and the end of its commands, in ns)
    u8 *rep_cpu = (u8 *)dkMemBlockGetCpuAddr(g->report_mem) + si * 64;
    const DkGpuAddr rep_gpu = dkMemBlockGetGpuAddr(g->report_mem) + (u64)si * 64;
    if (g->reported[si]) {
        u64 a, b;
        memcpy(&a, rep_cpu + 8, 8), memcpy(&b, rep_cpu + 24, 8);
        if (b > a && b - a < 1000000000ull) g->stats.gpu_ns += b - a, g->stats.gpu_frames++;
    }
    // a new size for the 3D picture: made again, once the GPU is done with the old one
    if (g->want_scale != g->scale) {
        dkQueueWaitIdle(g->queue);
        const u32 old = g->scale;
        dkMemBlockDestroy(g->hi.mem), dkMemBlockDestroy(g->hi_depth.mem);
        g->hi = Image{}, g->hi_depth = Image{};
        g->scale = g->want_scale;
        if (!make_image(g->hi, hw(), hh(), DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine) ||
            !make_image(g->hi_depth, hw(), hh(), DkImageFlags_UsageRender, DkImageFormat_Z24S8)) {
            fprintf(stderr, "[dk] the 3D picture couldn't be made at %ux%u\n", hw(), hh());
            g->failed = true;
            return false;
        }
        DkImageView v;
        dkImageViewDefaults(&v, &g->hi.img);
        dkImageDescriptorInitialize(&image_desc()[2], &v, false, false);
        fprintf(stderr, "[dk] the 3D drawn %ux larger, %ux%u (was %ux)\n", g->scale, hw(), hh(), old);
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
    u8 *up = (u8 *)dkMemBlockGetCpuAddr(g->upload_mem) + (size_t)si * 4 * k_screen_bytes;
    const DkGpuAddr up_gpu = dkMemBlockGetGpuAddr(g->upload_mem) + (u64)si * 4 * k_screen_bytes;
    bool used[2] = {false, false};
    for (int i = 0; i < count; i++) used[quads[i].screen & 1] = true;
    for (int s = 0; s < 4; s++) {
        if (!used[s & 1] || (s >= 2 && (!aux || !f3d))) continue;
        memcpy(up + s * k_screen_bytes, s < 2 ? screens[s] : aux[s - 2], k_screen_bytes);
        DkImageView v;
        dkImageViewDefaults(&v, s < 2 ? &g->screen[s].img : &g->aux[s - 2].img);
        const DkCopyBuf src{up_gpu + (u64)s * k_screen_bytes, 0, 0};
        const DkImageRect r{0, 0, 0, k_sw, k_sh, 1};
        dkCmdBufCopyBufferToImage(cmd, &src, &v, &r, 0);
    }
    // the overlay's pixels, when they changed
    if (overlay && overlay_version != g->ov_version) {
        u8 *op = (u8 *)dkMemBlockGetCpuAddr(g->ov_mem) + (size_t)si * k_w * k_h * 4;
        memcpy(op, overlay, k_w * k_h * 4);
        DkImageView v;
        dkImageViewDefaults(&v, &g->ov.img);
        const DkCopyBuf src{dkMemBlockGetGpuAddr(g->ov_mem) + (u64)si * k_w * k_h * 4, 0, 0};
        const DkImageRect r{0, 0, 0, k_w, k_h, 1};
        dkCmdBufCopyBufferToImage(cmd, &src, &v, &r, 0);
        g->ov_version = overlay_version;
    }
    dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);

    // the 3D, larger
    const bool hi = f3d && f3d->npolys > 0 && draw_3d(cmd, si, *f3d);
    if (hi) g->frames3d++, g->stats.polys += f3d->npolys;

    // the quads
    Vtx *vt = (Vtx *)dkMemBlockGetCpuAddr(g->vtx_mem) + (size_t)si * (k_max_quads + 1) * 4;
    for (int i = 0; i < count; i++) {
        const Quad &q = quads[i];
        for (int k = 0; k < 4; k++) {  // (a strip: top left, top right, bottom left, bottom right)
            const float u = (float)(k & 1), v = (float)(k >> 1);
            float su, sv;
            switch (q.turn & 3) {  // (as main.cpp's Item::to_screen)
            case 1: su = v, sv = 1.0f - u; break;
            case 2: su = 1.0f - u, sv = 1.0f - v; break;
            case 3: su = 1.0f - v, sv = u; break;
            default: su = u, sv = v;
            }
            Vtx &o = vt[i * 4 + k];
            o.pos_uv[0] = (q.x + u * q.w) / (float)k_w * 2.0f - 1.0f;
            o.pos_uv[1] = 1.0f - (q.y + v * q.h) / (float)k_h * 2.0f;
            o.pos_uv[2] = su, o.pos_uv[3] = sv;
            o.alpha_hi[0] = std::clamp(q.opacity, 0, 100) / 100.0f;
            o.alpha_hi[1] = hi && aux ? 1.0f : 0.0f;
        }
    }
    if (overlay)  // (the whole picture)
        for (int k = 0; k < 4; k++) {
            Vtx &o = vt[count * 4 + k];
            o.pos_uv[0] = (k & 1) ? 1.0f : -1.0f, o.pos_uv[1] = (k >> 1) ? -1.0f : 1.0f;
            o.pos_uv[2] = (float)(k & 1), o.pos_uv[3] = (float)(k >> 1);
            o.alpha_hi[0] = 1.0f, o.alpha_hi[1] = 0.0f;
        }
    u64 cpu_ns = armTicksToNs(armGetSystemTick() - c0);

    const int image = dkQueueAcquireImage(g->queue, g->swapchain);  // (waits for the display to give one back)
    const u64 c1 = armGetSystemTick();
    if (image < 0 || image > 1 || g->failed) {
        g->failed = true;
        return false;
    }
    DkImageView target;
    dkImageViewDefaults(&target, &g->swap[image].img);
    dkCmdBufBindRenderTarget(cmd, &target, nullptr);
    const DkViewport all{0.0f, 0.0f, (float)k_w, (float)k_h, 0.0f, 1.0f};
    const DkScissor all_s{0, 0, k_w, k_h};
    dkCmdBufSetViewports(cmd, 0, &all, 1);
    dkCmdBufSetScissors(cmd, 0, &all_s, 1);
    dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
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
    const DkShader *sh[2] = {&g->vsh, &g->fsh};
    dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
    const DkVtxAttribState attr[2] = {{0, 0, offsetof(Vtx, pos_uv), DkVtxAttribSize_4x32, DkVtxAttribType_Float, 0},
                                      {0, 0, offsetof(Vtx, alpha_hi), DkVtxAttribSize_2x32, DkVtxAttribType_Float, 0}};
    dkCmdBufBindVtxAttribState(cmd, attr, 2);
    const DkVtxBufferState buf{sizeof(Vtx), 0};
    dkCmdBufBindVtxBufferState(cmd, &buf, 1);
    const u32 vbytes = (k_max_quads + 1) * 4 * sizeof(Vtx);
    dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(g->vtx_mem) + (u64)si * vbytes, vbytes);
    dkCmdBufBindTexture(cmd, DkStage_Fragment, 1, dkMakeTextureHandle(2, 1));  // (the larger 3D: linear, it's shown smaller)
    for (int i = 0; i < count; i++) {
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(quads[i].screen & 1, 0));
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 2, dkMakeTextureHandle(3 + (quads[i].screen & 1), 0));
        dkCmdBufDraw(cmd, DkPrimitive_TriangleStrip, 4, 1, (u32)i * 4, 0);
    }
    if (overlay) {
        const DkShader *osh[2] = {&g->vsh, &g->ofsh};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, osh, 2);
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(k_overlay, 0));
        dkCmdBufDraw(cmd, DkPrimitive_TriangleStrip, 4, 1, (u32)count * 4, 0);
    }
    dkCmdBufReportCounter(cmd, DkCounter_Timestamp, rep_gpu + 16);
    g->reported[si] = true;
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
