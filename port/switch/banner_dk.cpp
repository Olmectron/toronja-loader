// The start screen drawn by the GPU (banner_dk.h says what and why). A device of its own, made before the game's renderer exists and
// closed before it starts: nothing here is shared with dkgl.cpp but the build's compiled shaders (dk_fixed_shaders.cpp).
//
// Conventions: deko3d's own (not GL's, as dkgl.cpp asks for): clip y = +1 is an image's first row, the top of the screen; clip z 0 to 1.
// What deko3d 0.5.0 gets wrong is avoided as in dkgl.cpp: no base vertex is ever passed (each mesh's indices count from the start of
// the one vertex buffer), and a blend's alpha factors are the colour's own (nothing reads the target's alpha).
#ifdef DKGL
#include <switch.h>

#include <deko3d.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "rt.h"

#include "banner3d.h"
#include "banner_dk.h"
#include "banner_dk_text.h"

extern "C" {
struct DkglFixedShader {
    unsigned long long hash;
    int vertex;
    const unsigned char *data;
    unsigned size;
};
extern const DkglFixedShader dkgl_fixed_shaders[];
extern const unsigned dkgl_fixed_count;
}

namespace {
constexpr u32 k_w = 1280, k_h = 720;
constexpr int k_slots = 3;  // frames whose memory (commands, vertices, the screen's picture) may still be read by the GPU
constexpr u32 k_cmd_slice = 256u << 10;
constexpr u32 k_code_size = 512u << 10;
constexpr u32 k_images = 64, k_samplers = 16;
constexpr DkMsMode k_ms = DkMsMode_4x;  // the model's edges smoothed (DkMsMode_1x: drawn straight into the display's image)
constexpr u32 k_block = 768;  // a material's uniform block: 720 bytes, to deko3d's alignment

u32 align_up(u32 v, u32 a) { return (v + a - 1) & ~(a - 1); }

struct Vtx {
    float pos[3], colour[4], primary[4], secondary[4], uv[6];
};
static_assert(sizeof(Vtx) == 84, "the vertex the model's shader reads");

struct MaterialBlock {  // std140, as model_fs declares it
    s32 src_rgb[6][4], op_rgb[6][4], src_a[6][4], op_a[6][4], comb[6][4];
    float scale[6][4], constant[6][4], buffer[4];
    s32 misc[4], has[4];
};
static_assert(sizeof(MaterialBlock) == 720, "the material block model_fs reads");

struct Image {
    DkMemBlock mem{};
    DkImage img;
    bool made = false;
};

struct Part {  // a mesh, as drawn
    u32 first_vertex = 0, vertices = 0, first_index = 0, indices = 0;
    u32 block = 0;  // its material's place in the uniform memory
    DkResHandle tex[3]{};
    bool opaque = true;
    u32 blend = 0, uses = 0;
    const banner3d::Material *material = nullptr;
};

struct State {
    DkDevice dev{};
    DkQueue queue{};
    DkCmdBuf cmd{};
    DkSwapchain swapchain{};
    DkMemBlock cmd_mem{}, code_mem{}, desc_mem{}, canvas_mem{}, vtx_mem{}, idx_mem{}, ubo_mem{}, upload_mem{};
    u32 code_at = 0;
    Image swap[2], canvas, colour, depth;
    std::vector<Image> textures;
    DkShader canvas_vs, canvas_fs, model_vs, model_fs;
    DkFence fence[k_slots];
    bool fence_on[k_slots]{};
    u32 frames = 0;
    bool failed = false, canvas_given = false;
    const banner3d::Model *model = nullptr;
    std::vector<Part> parts;
    u32 vertices = 0;
    std::vector<size_t> order;
    std::vector<float> nearness;
    u64 cpu_ticks = 0;
    u32 errors = 0;
} *g;

void on_error(void *, const char *context, DkResult result, const char *message) {
    if (!g) return;
    g->failed = true;
    if (g->errors++ < 12) LOG("[banner] deko3d refused something: error %d in %s: %s\n", (int)result, context ? context : "?", message ? message : "");
}

DkMemBlock block(u32 size, u32 flags) {
    DkMemBlockMaker m;
    dkMemBlockMakerDefaults(&m, g->dev, align_up(std::max<u32>(size, 1), DK_MEMBLOCK_ALIGNMENT));
    m.flags = flags;
    return dkMemBlockCreate(&m);
}
constexpr u32 k_cpu_gpu = DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;

bool make_image(Image &im, u32 w, u32 h, DkImageFormat format, u32 flags, DkMsMode ms = DkMsMode_1x) {
    DkImageLayoutMaker lm;
    dkImageLayoutMakerDefaults(&lm, g->dev);
    lm.flags = flags;
    lm.format = format;
    lm.dimensions[0] = w, lm.dimensions[1] = h;
    if (ms != DkMsMode_1x) lm.type = DkImageType_2DMS, lm.msMode = ms;
    DkImageLayout layout;
    dkImageLayoutInitialize(&layout, &lm);
    im.mem = block(align_up((u32)dkImageLayoutGetSize(&layout), std::max<u32>(dkImageLayoutGetAlignment(&layout), 0x1000)),
                   DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
    if (!im.mem) return false;
    dkImageInitialize(&im.img, &layout, im.mem, 0);
    im.made = true;
    return true;
}
void free_image(Image &im) {
    if (im.mem) dkMemBlockDestroy(im.mem);
    im.mem = {}, im.made = false;
}

u64 fnv64(const char *s) {
    u64 h = 0xcbf29ce484222325ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x100000001b3ull;
    return h;
}
// One of the build's compiled shaders (a .dksh: its control section, then its code), by its text
bool load_shader(DkShader &sh, bool vertex, const char *text) {
    const u64 hash = fnv64(text);
    const DkglFixedShader *f = nullptr;
    for (unsigned i = 0; i < dkgl_fixed_count; i++)
        if (dkgl_fixed_shaders[i].hash == hash && (dkgl_fixed_shaders[i].vertex != 0) == vertex) f = &dkgl_fixed_shaders[i];
    struct {
        u32 magic, header_size, control_size, code_size, programs_off, num_programs;
    } hd;
    if (!f || f->size < sizeof hd) {
        LOG("[banner] a shader of the start screen is not in this build (tools/switch/dk_shaders.py fixed makes them)\n");
        return false;
    }
    memcpy(&hd, f->data, sizeof hd);
    const u32 need = align_up(hd.code_size, DK_SHADER_CODE_ALIGNMENT);
    if (hd.magic != 0x48534b44u || hd.control_size < sizeof hd || !hd.code_size || (u64)hd.control_size + hd.code_size > f->size ||
        g->code_at + need + DK_SHADER_CODE_UNUSABLE_SIZE > k_code_size)
        return false;
    memcpy((u8 *)dkMemBlockGetCpuAddr(g->code_mem) + g->code_at, f->data + hd.control_size, hd.code_size);
    DkShaderMaker sm;
    dkShaderMakerDefaults(&sm, g->code_mem, g->code_at);
    sm.control = f->data;  // (the build's own bytes, there as long as the program)
    sm.programId = 0;
    dkShaderInitialize(&sh, &sm);
    g->code_at += need;
    return dkShaderIsValid(&sh) && dkShaderGetStage(&sh) == (vertex ? DkStage_Vertex : DkStage_Fragment);
}

DkImageDescriptor *image_desc() { return (DkImageDescriptor *)dkMemBlockGetCpuAddr(g->desc_mem); }
DkSamplerDescriptor *sampler_desc() { return (DkSamplerDescriptor *)((u8 *)image_desc() + k_images * sizeof(DkImageDescriptor)); }
void bind_descriptors() {
    const DkGpuAddr at = dkMemBlockGetGpuAddr(g->desc_mem);
    dkCmdBufBindImageDescriptorSet(g->cmd, at, k_images);
    dkCmdBufBindSamplerDescriptorSet(g->cmd, at + k_images * sizeof(DkImageDescriptor), k_samplers);
}
// a list of its own, run to its end: for what is sent once (a texture)
void begin_once() {
    dkQueueWaitIdle(g->queue);
    dkCmdBufClear(g->cmd);
    dkCmdBufAddMemory(g->cmd, g->cmd_mem, 0, k_cmd_slice);
}
void run_once() {
    dkQueueSubmitCommands(g->queue, dkCmdBufFinishList(g->cmd));
    dkQueueWaitIdle(g->queue);
}

// a sampler for each pair of the 3DS's wrap modes (0 clamp, 1 its border, 2 repeat, 3 mirror); number 0 clamps both ways
u32 sampler_of(u8 wrap_u, u8 wrap_v) {
    const auto kind = [](u8 m) { return m == 0 ? 0u : m == 1 ? 3u : m == 3 ? 2u : 1u; };  // (1: its border, which is clear)
    return kind(wrap_u) * 4 + kind(wrap_v);
}

void close_all() {
    if (!g) return;
    if (g->queue) dkQueueWaitIdle(g->queue);
    if (g->queue) dkQueueDestroy(g->queue);
    if (g->cmd) dkCmdBufDestroy(g->cmd);
    if (g->swapchain) dkSwapchainDestroy(g->swapchain);
    for (Image *im : {&g->swap[0], &g->swap[1], &g->canvas, &g->colour, &g->depth}) free_image(*im);
    for (Image &im : g->textures) free_image(im);
    for (DkMemBlock m : {g->cmd_mem, g->code_mem, g->desc_mem, g->canvas_mem, g->vtx_mem, g->idx_mem, g->ubo_mem, g->upload_mem})
        if (m) dkMemBlockDestroy(m);
    if (g->dev) dkDeviceDestroy(g->dev);
    delete g;
    g = nullptr;
}

DkBlendFactor factor_of(u32 code) {  // the 3DS's blend factors; what is drawn on counts as solid (its alpha 1)
    switch (code) {
    case 0: return DkBlendFactor_Zero;
    case 2: return DkBlendFactor_SrcColor;
    case 3: return DkBlendFactor_InvSrcColor;
    case 4: return DkBlendFactor_DstColor;
    case 5: return DkBlendFactor_InvDstColor;
    case 6: return DkBlendFactor_SrcAlpha;
    case 7: return DkBlendFactor_InvSrcAlpha;
    case 9: return DkBlendFactor_Zero;
    default: return DkBlendFactor_One;
    }
}

const banner3d::Material &plain_material() {  // a mesh with no material: its vertices' own colours
    static const banner3d::Material plain = [] {
        banner3d::Material m;
        banner3d::Stage st;
        st.src_rgb[0] = st.src_a[0] = 3;
        st.src_rgb[1] = st.src_a[1] = 0;
        st.comb_rgb = st.comb_a = 1;
        m.uses = (1u << 3) | 1u;
        m.stages.push_back(st);
        return m;
    }();
    return plain;
}

void fill_block(MaterialBlock &b, const banner3d::Material &m, const bool has[3]) {
    memset(&b, 0, sizeof b);
    static const float nothing[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const size_t n = std::min<size_t>(m.stages.size(), 6);
    for (size_t i = 0; i < n; i++) {
        const banner3d::Stage &st = m.stages[i];
        for (int k = 0; k < 3; k++) {
            b.src_rgb[i][k] = st.src_rgb[k], b.op_rgb[i][k] = st.op_rgb[k];
            b.src_a[i][k] = st.src_a[k], b.op_a[i][k] = st.op_a[k];
        }
        b.comb[i][0] = st.comb_rgb, b.comb[i][1] = st.comb_a, b.comb[i][2] = st.buffer_rgb, b.comb[i][3] = st.buffer_a;
        b.scale[i][0] = st.scale_rgb, b.scale[i][1] = st.scale_a;
        const float *c = st.constant < 6 ? m.constant[st.constant] : st.constant == 6 ? m.emission : st.constant == 7 ? m.ambient
                         : st.constant == 8 ? m.diffuse : st.constant == 9 ? m.spec0 : st.constant == 10 ? m.spec1 : nothing;
        memcpy(b.constant[i], c, 16);
    }
    memcpy(b.buffer, m.buffer, 16);
    b.misc[0] = (s32)n, b.misc[1] = (s32)(m.alpha_test & 1), b.misc[2] = (s32)(m.alpha_test >> 4 & 7), b.misc[3] = (s32)(m.alpha_test >> 8 & 255);
    for (int t = 0; t < 3; t++) b.has[t] = has[t];
}
}  // namespace

extern "C" bool nx_banner_dk_open(void *native_window) {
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
        g->cmd_mem = block(k_slots * k_cmd_slice, k_cpu_gpu);
        g->code_mem = block(k_code_size, k_cpu_gpu | DkMemBlockFlags_Code);
        g->desc_mem = block(k_images * sizeof(DkImageDescriptor) + k_samplers * sizeof(DkSamplerDescriptor), k_cpu_gpu);
        g->canvas_mem = block(k_slots * k_w * k_h * 4, k_cpu_gpu);
        ok = g->queue && g->cmd && g->cmd_mem && g->code_mem && g->desc_mem && g->canvas_mem;
    }
    ok = ok && load_shader(g->canvas_vs, true, banner_text::canvas_vs) && load_shader(g->canvas_fs, false, banner_text::canvas_fs) &&
         load_shader(g->model_vs, true, banner_text::model_vs) && load_shader(g->model_fs, false, banner_text::model_fs);
    const u32 target = DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
    ok = ok && make_image(g->swap[0], k_w, k_h, DkImageFormat_RGBA8_Unorm, target | DkImageFlags_UsagePresent) &&
         make_image(g->swap[1], k_w, k_h, DkImageFormat_RGBA8_Unorm, target | DkImageFlags_UsagePresent) &&
         make_image(g->canvas, k_w, k_h, DkImageFormat_RGBA8_Unorm, DkImageFlags_Usage2DEngine) &&
         make_image(g->depth, k_w, k_h, DkImageFormat_Z24S8, DkImageFlags_UsageRender, k_ms) &&
         (k_ms == DkMsMode_1x || make_image(g->colour, k_w, k_h, DkImageFormat_RGBA8_Unorm, target, k_ms));
    if (ok) {
        memset(dkMemBlockGetCpuAddr(g->desc_mem), 0, dkMemBlockGetSize(g->desc_mem));
        DkImageView v;
        dkImageViewDefaults(&v, &g->canvas.img);
        dkImageDescriptorInitialize(&image_desc()[0], &v, false, false);
        static const DkWrapMode k_wrap[4] = {DkWrapMode_ClampToEdge, DkWrapMode_Repeat, DkWrapMode_MirroredRepeat, DkWrapMode_ClampToBorder};
        for (u32 i = 0; i < 16; i++) {
            DkSampler s;
            dkSamplerDefaults(&s);
            s.minFilter = s.magFilter = DkFilter_Linear;
            s.wrapMode[0] = k_wrap[i / 4], s.wrapMode[1] = k_wrap[i % 4];
            for (auto &c : s.borderColor) c.value_f = 0.0f;
            dkSamplerDescriptorInitialize(&sampler_desc()[i], &s);
        }
        const DkImage *imgs[2] = {&g->swap[0].img, &g->swap[1].img};
        DkSwapchainMaker sm;
        dkSwapchainMakerDefaults(&sm, g->dev, native_window, imgs, 2);
        g->swapchain = dkSwapchainCreate(&sm);
        ok = g->swapchain != nullptr;
        if (ok) dkSwapchainSetSwapInterval(g->swapchain, 1);
    }
    if (!ok || g->failed) {
        LOG("[banner] the start screen's GPU drawing could not be set up: it is drawn in software\n");
        close_all();
        return false;
    }
    LOG("[banner] the start screen is drawn by the GPU (deko3d, %s)\n", k_ms == DkMsMode_1x ? "no smoothing" : "edges smoothed");
    return true;
}

extern "C" bool nx_banner_dk_model(const banner3d::Model *model) {
    if (!g || g->failed) return false;
    g->model = nullptr;
    g->parts.clear();
    if (!model) return true;
    if (model->textures.size() + 1 > k_images) return false;
    // its textures
    u32 largest = 0;
    for (const banner3d::Texture &t : model->textures) largest = std::max<u32>(largest, (u32)t.w * (u32)t.h * 4);
    if (largest) {
        g->upload_mem = block(largest, k_cpu_gpu);
        if (!g->upload_mem) return false;
    }
    g->textures.resize(model->textures.size());
    for (size_t i = 0; i < model->textures.size(); i++) {
        const banner3d::Texture &t = model->textures[i];
        if (t.w <= 0 || t.h <= 0 || t.px.size() < (size_t)t.w * t.h) continue;
        if (!make_image(g->textures[i], (u32)t.w, (u32)t.h, DkImageFormat_RGBA8_Unorm, DkImageFlags_Usage2DEngine)) return false;
        memcpy(dkMemBlockGetCpuAddr(g->upload_mem), t.px.data(), (size_t)t.w * t.h * 4);
        DkImageView v;
        dkImageViewDefaults(&v, &g->textures[i].img);
        begin_once();
        const DkCopyBuf src{dkMemBlockGetGpuAddr(g->upload_mem), 0, 0};
        const DkImageRect r{0, 0, 0, (u32)t.w, (u32)t.h, 1};
        dkCmdBufCopyBufferToImage(g->cmd, &src, &v, &r, 0);
        run_once();
        dkImageDescriptorInitialize(&image_desc()[1 + i], &v, false, false);
    }
    // its meshes: one vertex buffer and one index buffer for all, each mesh's indices counting from the buffer's start
    u32 vertices = 0, indices = 0;
    for (const banner3d::Mesh &m : model->meshes) vertices += (u32)m.verts.size(), indices += (u32)(m.indices.size() / 3 * 3);
    g->vertices = vertices;
    g->vtx_mem = block(k_slots * std::max<u32>(vertices, 1) * sizeof(Vtx), k_cpu_gpu);
    g->idx_mem = block(std::max<u32>(indices, 1) * 4, k_cpu_gpu);
    g->ubo_mem = block((u32)(model->meshes.size() + 1) * k_block, k_cpu_gpu);
    if (!g->vtx_mem || !g->idx_mem || !g->ubo_mem) return false;
    u32 *idx = (u32 *)dkMemBlockGetCpuAddr(g->idx_mem);
    u8 *ubo = (u8 *)dkMemBlockGetCpuAddr(g->ubo_mem);
    u32 v_at = 0, i_at = 0;
    for (size_t mi = 0; mi < model->meshes.size(); mi++) {
        const banner3d::Mesh &mesh = model->meshes[mi];
        const banner3d::Material &material =
            mesh.material >= 0 && (size_t)mesh.material < model->materials.size() ? model->materials[(size_t)mesh.material] : plain_material();
        Part p;
        p.first_vertex = v_at, p.vertices = (u32)mesh.verts.size();
        p.first_index = i_at;
        for (size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
            const u32 a = mesh.indices[t], b = mesh.indices[t + 1], c = mesh.indices[t + 2];
            if (a >= p.vertices || b >= p.vertices || c >= p.vertices) continue;
            idx[i_at++] = v_at + a, idx[i_at++] = v_at + b, idx[i_at++] = v_at + c;
        }
        p.indices = i_at - p.first_index;
        v_at += p.vertices;
        p.material = &material;
        p.opaque = material.Opaque();
        p.blend = material.blend, p.uses = material.uses;
        bool has[3];
        for (int t = 0; t < 3; t++) {
            const int index = material.texture[t];
            has[t] = (material.uses & (8u << t)) != 0 && index >= 0 && (size_t)index < g->textures.size() && g->textures[(size_t)index].made;
            p.tex[t] = has[t] ? dkMakeTextureHandle(1 + (u32)index, sampler_of(material.wrap[t][0], material.wrap[t][1])) : dkMakeTextureHandle(0, 0);
        }
        p.block = (u32)mi * k_block;
        MaterialBlock mb;
        fill_block(mb, material, has);
        memcpy(ubo + p.block, &mb, sizeof mb);
        g->parts.push_back(p);
    }
    if (g->failed) return false;
    g->model = model;
    LOG("[banner] the banner on the GPU: %zu meshes, %u vertices, %u triangles, %zu textures\n", model->meshes.size(), vertices, indices / 3,
        model->textures.size());
    return true;
}

extern "C" bool nx_banner_dk_frame(const std::uint32_t *canvas, const banner3d::Frame *frame, int x, int y, int w, int h) {
    if (!g || g->failed) return false;
    const u64 began = armGetSystemTick();
    const int slot = (int)(g->frames % k_slots);
    if (g->fence_on[slot]) dkFenceWait(&g->fence[slot], -1);
    dkCmdBufClear(g->cmd);
    dkCmdBufAddMemory(g->cmd, g->cmd_mem, (u32)slot * k_cmd_slice, k_cmd_slice);
    DkCmdBuf cmd = g->cmd;
    bind_descriptors();

    if (canvas) {
        const u32 at = (u32)slot * k_w * k_h * 4;
        memcpy((u8 *)dkMemBlockGetCpuAddr(g->canvas_mem) + at, canvas, k_w * k_h * 4);
        DkImageView v;
        dkImageViewDefaults(&v, &g->canvas.img);
        const DkCopyBuf src{dkMemBlockGetGpuAddr(g->canvas_mem) + at, 0, 0};
        const DkImageRect r{0, 0, 0, k_w, k_h, 1};
        dkCmdBufCopyBufferToImage(cmd, &src, &v, &r, 0);
        dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image);
        g->canvas_given = true;
    }

    // the model's vertices, where banner3d placed and lit them
    const banner3d::Model *model = g->model;
    bool draw_model = model && frame && g->canvas_given && w > 0 && h > 0 && frame->lit.size() == model->meshes.size() &&
                      g->parts.size() == model->meshes.size();
    if (draw_model) {
        float z_lo = 1e30f, z_hi = -1e30f;
        for (size_t mi = 0; mi < g->parts.size() && draw_model; mi++) {
            if (frame->lit[mi].size() != g->parts[mi].vertices) draw_model = false;
            for (const banner3d::detail::Lit &l : frame->lit[mi]) z_lo = std::min(z_lo, l.z), z_hi = std::max(z_hi, l.z);
        }
        if (draw_model) {
            const float z_scale = z_hi > z_lo ? 0.98f / (z_hi - z_lo) : 0.0f;
            Vtx *out = (Vtx *)dkMemBlockGetCpuAddr(g->vtx_mem) + (size_t)slot * std::max<u32>(g->vertices, 1);
            g->nearness.assign(g->parts.size(), 0.0f);
            for (size_t mi = 0; mi < g->parts.size(); mi++) {
                const banner3d::Mesh &mesh = model->meshes[mi];
                const Part &p = g->parts[mi];
                const banner3d::Material &m = *p.material;
                const std::vector<banner3d::detail::Lit> &lit = frame->lit[mi];
                float sum = 0.0f;
                for (u32 i = 0; i < p.vertices; i++) {
                    const banner3d::detail::Lit &l = lit[i];
                    const banner3d::Vertex &v = mesh.verts[i];
                    Vtx &o = out[p.first_vertex + i];
                    sum += l.z;
                    o.pos[0] = l.x / (float)w * 2.0f - 1.0f;
                    o.pos[1] = 1.0f - l.y / (float)h * 2.0f;
                    o.pos[2] = 0.01f + (z_hi - l.z) * z_scale;  // (the nearest the least)
                    for (int k = 0; k < 4; k++) o.colour[k] = p.uses & 1u ? (float)v.color[k] * (1.0f / 255.0f) : 1.0f;
                    for (int k = 0; k < 3; k++) o.primary[k] = p.uses & 2u ? l.primary[k] : 1.0f;
                    o.primary[3] = 1.0f;
                    for (int k = 0; k < 4; k++) o.secondary[k] = p.uses & 4u ? l.secondary[k] : k == 3 ? 1.0f : 0.0f;
                    for (int t = 0; t < 3; t++) {
                        const banner3d::Coordinator &c = m.coord[t];
                        const int s = std::clamp(c.source, 0, 2);
                        const float u = c.method == 2 ? l.env[0] : v.uv[s][0], vv = c.method == 2 ? l.env[1] : v.uv[s][1];
                        o.uv[t * 2] = c.m[0] * u + c.m[1] * vv + c.m[2];
                        o.uv[t * 2 + 1] = 1.0f - (c.m[3] * u + c.m[4] * vv + c.m[5]);  // (a texture's first row is its top)
                    }
                }
                g->nearness[mi] = p.vertices ? sum / (float)p.vertices : 0.0f;
            }
        }
    }

    const u64 waited = armGetSystemTick();
    const int image = dkQueueAcquireImage(g->queue, g->swapchain);  // (waits for the display to give one back)
    g->cpu_ticks -= armGetSystemTick() - waited;
    if (image < 0 || image > 1 || g->failed) {
        g->failed = true;
        return false;
    }
    DkImageView target, depth, shown;
    dkImageViewDefaults(&shown, &g->swap[image].img);
    dkImageViewDefaults(&target, k_ms == DkMsMode_1x ? &g->swap[image].img : &g->colour.img);
    dkImageViewDefaults(&depth, &g->depth.img);
    dkCmdBufBindRenderTarget(cmd, &target, &depth);
    const DkViewport all{0.0f, 0.0f, (float)k_w, (float)k_h, 0.0f, 1.0f};
    const DkScissor all_s{0, 0, k_w, k_h};
    dkCmdBufSetViewports(cmd, 0, &all, 1);
    dkCmdBufSetScissors(cmd, 0, &all_s, 1);
    DkRasterizerState rs;
    dkRasterizerStateDefaults(&rs);
    rs.cullMode = DkFace_None;
    dkCmdBufBindRasterizerState(cmd, &rs);
    DkMultisampleState ms;
    dkMultisampleStateDefaults(&ms);
    ms.mode = k_ms, ms.rasterizerMode = k_ms;
    dkCmdBufBindMultisampleState(cmd, &ms);
    DkColorWriteState cw;
    dkColorWriteStateDefaults(&cw);
    dkCmdBufBindColorWriteState(cmd, &cw);
    dkCmdBufClearDepthStencil(cmd, true, 1.0f, 0xff, 0);

    // the screen's picture, over all of it
    DkColorState solid;
    dkColorStateDefaults(&solid);
    dkCmdBufBindColorState(cmd, &solid);
    DkDepthStencilState ds;
    dkDepthStencilStateDefaults(&ds);
    ds.depthTestEnable = false, ds.depthWriteEnable = false;
    dkCmdBufBindDepthStencilState(cmd, &ds);
    if (g->canvas_given) {
        const DkShader *sh[2] = {&g->canvas_vs, &g->canvas_fs};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
        dkCmdBufBindTexture(cmd, DkStage_Fragment, 0, dkMakeTextureHandle(0, 0));
        const DkVtxAttribState none{};
        dkCmdBufBindVtxAttribState(cmd, &none, 0);
        dkCmdBufDraw(cmd, DkPrimitive_Triangles, 3, 1, 0, 0);
    } else {
        dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.9f, 0.9f, 0.9f, 1.0f);
    }

    if (draw_model) {
        const DkViewport vp{(float)x, (float)y, (float)w, (float)h, 0.0f, 1.0f};
        const int sx = std::clamp(x, 0, (int)k_w), sy = std::clamp(y, 0, (int)k_h);
        const DkScissor sc{(u32)sx, (u32)sy, (u32)std::clamp(x + w - sx, 0, (int)k_w - sx), (u32)std::clamp(y + h - sy, 0, (int)k_h - sy)};
        dkCmdBufSetViewports(cmd, 0, &vp, 1);
        dkCmdBufSetScissors(cmd, 0, &sc, 1);
        const DkShader *sh[2] = {&g->model_vs, &g->model_fs};
        dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, sh, 2);
        DkVtxAttribState attr[6]{};
        static const u32 k_off[6] = {0, 12, 28, 44, 60, 76};
        static const DkVtxAttribSize k_size[6] = {DkVtxAttribSize_3x32, DkVtxAttribSize_4x32, DkVtxAttribSize_4x32,
                                                  DkVtxAttribSize_4x32, DkVtxAttribSize_4x32, DkVtxAttribSize_2x32};
        for (int i = 0; i < 6; i++) attr[i].bufferId = 0, attr[i].offset = k_off[i], attr[i].size = k_size[i], attr[i].type = DkVtxAttribType_Float;
        dkCmdBufBindVtxAttribState(cmd, attr, 6);
        const DkVtxBufferState buf{sizeof(Vtx), 0};
        dkCmdBufBindVtxBufferState(cmd, &buf, 1);
        const u32 vtx_bytes = std::max<u32>(g->vertices, 1) * sizeof(Vtx);
        dkCmdBufBindVtxBuffer(cmd, 0, dkMemBlockGetGpuAddr(g->vtx_mem) + (u64)slot * vtx_bytes, vtx_bytes);
        dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint32, dkMemBlockGetGpuAddr(g->idx_mem));
        // what blends, from the farthest to the nearest, after all that is solid (as banner3d's own drawing orders them)
        g->order.resize(g->parts.size());
        for (size_t i = 0; i < g->order.size(); i++) g->order[i] = i;
        std::stable_sort(g->order.begin(), g->order.end(), [](size_t a, size_t b) { return g->nearness[a] < g->nearness[b]; });
        for (int pass = 0; pass < 2; pass++) {
            for (size_t oi = 0; oi < g->parts.size(); oi++) {
                const Part &p = g->parts[pass == 0 ? oi : g->order[oi]];
                if (p.opaque != (pass == 0) || !p.indices) continue;
                DkDepthStencilState z;
                dkDepthStencilStateDefaults(&z);
                z.depthTestEnable = true, z.depthWriteEnable = p.opaque;
                z.depthCompareOp = p.opaque ? DkCompareOp_Lequal : DkCompareOp_Less;
                dkCmdBufBindDepthStencilState(cmd, &z);
                DkColorState cs;
                dkColorStateDefaults(&cs);
                dkColorStateSetBlendEnable(&cs, 0, !p.opaque);
                dkCmdBufBindColorState(cmd, &cs);
                if (!p.opaque) {
                    DkBlendState bs;
                    dkBlendStateDefaults(&bs);
                    const u32 eq = p.blend & 7;
                    bs.colorBlendOp = bs.alphaBlendOp = eq == 1 ? DkBlendOp_Sub : eq == 2 ? DkBlendOp_RevSub : DkBlendOp_Add;
                    bs.srcColorBlendFactor = bs.srcAlphaBlendFactor = factor_of(p.blend >> 16 & 15);
                    bs.dstColorBlendFactor = bs.dstAlphaBlendFactor = factor_of(p.blend >> 20 & 15);
                    dkCmdBufBindBlendState(cmd, 0, &bs);
                }
                dkCmdBufBindUniformBuffer(cmd, DkStage_Fragment, 0, dkMemBlockGetGpuAddr(g->ubo_mem) + p.block, k_block);
                dkCmdBufBindTextures(cmd, DkStage_Fragment, 0, p.tex, 3);
                dkCmdBufDrawIndexed(cmd, DkPrimitive_Triangles, p.indices, 1, p.first_index, 0, 0);
            }
        }
    }
    if (k_ms != DkMsMode_1x) {
        dkCmdBufBarrier(cmd, DkBarrier_Fragments, 0);
        dkCmdBufResolveImage(cmd, &target, &shown);
    }
    dkCmdBufSignalFence(cmd, &g->fence[slot], false);
    g->fence_on[slot] = true;
    dkQueueSubmitCommands(g->queue, dkCmdBufFinishList(cmd));
    g->cpu_ticks += armGetSystemTick() - began;
    dkQueuePresentImage(g->queue, g->swapchain, image);
    g->frames++;
    if (dkQueueIsInErrorState(g->queue)) {
        if (!g->failed) LOG("[banner] the GPU's queue is in its error state: the start screen goes on in software\n");
        g->failed = true;
    }
    return !g->failed;
}

extern "C" void nx_banner_dk_close() {
    if (!g) return;
    LOG("[banner] the GPU drew %u frames of the start screen, %u us of this thread each%s\n", g->frames,
        g->frames ? (unsigned)(armTicksToNs(g->cpu_ticks / g->frames) / 1000) : 0u, g->failed ? "; it stopped at an error" : "");
    close_all();
}
#endif  // DKGL
