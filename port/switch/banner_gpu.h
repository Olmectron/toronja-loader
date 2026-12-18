// What the GPU's drawings of the start screen's banner share, whatever the graphics library under them (banner_gl.cpp, OpenGL on the
// Switch 2): the vertex the model's shaders read, a material as their uniform block, and the model's vertices as banner3d placed and lit
// them. banner_dk.cpp (deko3d, the first Switch) has the same three, written there first.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "banner3d.h"

namespace banner_gpu {

struct Vtx {
    float pos[3], colour[4], primary[4], secondary[4], uv[6];
};
static_assert(sizeof(Vtx) == 84, "the vertex the model's shader reads");

struct MaterialBlock {  // std140, as banner_dk_text.h's model_fs declares it
    std::int32_t src_rgb[6][4], op_rgb[6][4], src_a[6][4], op_a[6][4], comb[6][4];
    float scale[6][4], constant[6][4], buffer[4];
    std::int32_t misc[4], has[4];
};
static_assert(sizeof(MaterialBlock) == 720, "the material block model_fs reads");

inline const banner3d::Material &plain_material() {  // a mesh with no material: its vertices' own colours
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
inline const banner3d::Material &material_of(const banner3d::Model &model, const banner3d::Mesh &mesh) {
    return mesh.material >= 0 && (std::size_t)mesh.material < model.materials.size() ? model.materials[(std::size_t)mesh.material] : plain_material();
}

inline void fill_block(MaterialBlock &b, const banner3d::Material &m, const bool has[3]) {
    std::memset(&b, 0, sizeof b);
    static const float nothing[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const std::size_t n = std::min<std::size_t>(m.stages.size(), 6);
    for (std::size_t i = 0; i < n; i++) {
        const banner3d::Stage &st = m.stages[i];
        for (int k = 0; k < 3; k++) {
            b.src_rgb[i][k] = st.src_rgb[k], b.op_rgb[i][k] = st.op_rgb[k];
            b.src_a[i][k] = st.src_a[k], b.op_a[i][k] = st.op_a[k];
        }
        b.comb[i][0] = st.comb_rgb, b.comb[i][1] = st.comb_a, b.comb[i][2] = st.buffer_rgb, b.comb[i][3] = st.buffer_a;
        b.scale[i][0] = st.scale_rgb, b.scale[i][1] = st.scale_a;
        const float *c = st.constant < 6 ? m.constant[st.constant] : st.constant == 6 ? m.emission : st.constant == 7 ? m.ambient
                         : st.constant == 8 ? m.diffuse : st.constant == 9 ? m.spec0 : st.constant == 10 ? m.spec1 : nothing;
        std::memcpy(b.constant[i], c, 16);
    }
    std::memcpy(b.buffer, m.buffer, 16);
    b.misc[0] = (std::int32_t)n, b.misc[1] = (std::int32_t)(m.alpha_test & 1), b.misc[2] = (std::int32_t)(m.alpha_test >> 4 & 7),
    b.misc[3] = (std::int32_t)(m.alpha_test >> 8 & 255);
    for (int t = 0; t < 3; t++) b.has[t] = has[t];
}

// Every mesh's vertices, one mesh after another, into out (the model's vertex count of them): clip x and y from the picture of w x h
// the frame was made for (y up), z from 0.01 (the nearest) to 0.99. nearness: each mesh's mean depth, larger the nearer, for the order of
// what blends. false: the frame is not this model's.
inline bool fill_vertices(const banner3d::Model &model, const banner3d::Frame &frame, int w, int h, Vtx *out, std::vector<float> &nearness) {
    if (frame.lit.size() != model.meshes.size() || w <= 0 || h <= 0) return false;
    float z_lo = 1e30f, z_hi = -1e30f;
    for (std::size_t mi = 0; mi < model.meshes.size(); mi++) {
        if (frame.lit[mi].size() != model.meshes[mi].verts.size()) return false;
        for (const banner3d::detail::Lit &l : frame.lit[mi]) z_lo = std::min(z_lo, l.z), z_hi = std::max(z_hi, l.z);
    }
    const float z_scale = z_hi > z_lo ? 0.98f / (z_hi - z_lo) : 0.0f;
    nearness.assign(model.meshes.size(), 0.0f);
    for (std::size_t mi = 0; mi < model.meshes.size(); mi++) {
        const banner3d::Mesh &mesh = model.meshes[mi];
        const banner3d::Material &m = material_of(model, mesh);
        const std::vector<banner3d::detail::Lit> &lit = frame.lit[mi];
        float sum = 0.0f;
        for (std::size_t i = 0; i < mesh.verts.size(); i++) {
            const banner3d::detail::Lit &l = lit[i];
            const banner3d::Vertex &v = mesh.verts[i];
            Vtx &o = *out++;
            sum += l.z;
            o.pos[0] = l.x / (float)w * 2.0f - 1.0f;
            o.pos[1] = 1.0f - l.y / (float)h * 2.0f;
            o.pos[2] = 0.01f + (z_hi - l.z) * z_scale;
            for (int k = 0; k < 4; k++) o.colour[k] = m.uses & 1u ? (float)v.color[k] * (1.0f / 255.0f) : 1.0f;
            for (int k = 0; k < 3; k++) o.primary[k] = m.uses & 2u ? l.primary[k] : 1.0f;
            o.primary[3] = 1.0f;
            for (int k = 0; k < 4; k++) o.secondary[k] = m.uses & 4u ? l.secondary[k] : k == 3 ? 1.0f : 0.0f;
            for (int t = 0; t < 3; t++) {
                const banner3d::Coordinator &c = m.coord[t];
                const int s = std::clamp(c.source, 0, 2);
                const float u = c.method == 2 ? l.env[0] : v.uv[s][0], vv = c.method == 2 ? l.env[1] : v.uv[s][1];
                o.uv[t * 2] = c.m[0] * u + c.m[1] * vv + c.m[2];
                o.uv[t * 2 + 1] = 1.0f - (c.m[3] * u + c.m[4] * vv + c.m[5]);  // (a texture's first row is its top)
            }
        }
        nearness[mi] = mesh.verts.empty() ? 0.0f : sum / (float)mesh.verts.size();
    }
    return true;
}

}  // namespace banner_gpu
