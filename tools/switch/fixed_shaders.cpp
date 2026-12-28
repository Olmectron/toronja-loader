// A program for the PC (tools/switch/dk_shaders.py builds and runs it): writes the text of every shader the deko3d build needs whatever
// the game, each as <v|f>_<fnv64 of the text>.glsl, the name port/switch/dkgl.cpp looks a compiled shader up by. The texts are made by
// the same code the console runs (shadergen.cpp, shader_text.h), so the hashes are the console's.
//
//   fixed_shaders <out folder>
//   fixed_shaders keys <out folder> <key log>...     the fragment shaders of the states in logs of keys (records: a length, the key;
//                                                    the console's fs_keys.bin, tools/tev_to_log.py's and tools/fs_variants.py's output)
#include <cstdio>
#include <cstring>
#include <string>

#include "gpu/pica.h"
#include "banner_dk_text.h"
#include "filter_texts.h"
#include "shader_text.h"
#include "shadergen.h"

namespace gpu {  // what shadergen.cpp calls for a game's vertex programs: not needed for these
std::string shader_glsl_spec(const ShaderProgram *, u32, u32, const u8 (*)[4], u32 *, u32) { return ""; }
std::string shader_glsl_gs(const ShaderProgram *, u32, u32, const u8 (*)[4], u64, u32, bool, u32 *, u32, u32) { return ""; }
int shader_outline_normal(const ShaderProgram *, u32) { return 0; }
u32 shader_emit_loops(const ShaderProgram *, u32) { return 0; }  // (shaderkeys.cpp's vertex keys: not made here)
void shader_entry_info(const ShaderProgram *, u32, u64 *id, u32 *bmask, u32 *lmask) { *id = 0, *bmask = *lmask = 0; }
}  // namespace gpu

static unsigned long long fnv64(const std::string &s) {
    unsigned long long h = 0xcbf29ce484222325ull;
    for (unsigned char c : s) h = (h ^ c) * 0x100000001b3ull;
    return h;
}

static int put(const char *dir, bool vertex, std::string text, const char *what) {
    // as dkgl.cpp's find_shader names it: "#version 430" and "#version 450" are one shader, the 450 one
    if (text.compare(0, 12, "#version 430") == 0) text[10] = '5';
    char path[512];
    snprintf(path, sizeof path, "%s/%c_%016llx.glsl", dir, vertex ? 'v' : 'f', fnv64(text));
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "can't write %s\n", path);
        return 1;
    }
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
    printf("%c_%016llx  %s\n", vertex ? 'v' : 'f', fnv64(text), what);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: fixed_shaders <out folder>\n");
        return 2;
    }
    if (argc >= 4 && !strcmp(argv[1], "keys")) {
        unsigned made = 0, states = 0;
        for (int a = 3; a < argc; a++) {
            FILE *f = fopen(argv[a], "rb");
            if (!f) {
                fprintf(stderr, "can't read %s\n", argv[a]);
                return 1;
            }
            std::string d;
            char buf[65536];
            for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) d.append(buf, n);
            fclose(f);
            for (size_t p = 0; p + 4 <= d.size();) {
                unsigned n;
                memcpy(&n, d.data() + p, 4);
                if (n > gpu::FS_KEY_WORDS * 4 || n % 4 || p + 4 + n > d.size()) {
                    fprintf(stderr, "%s: not a log of fragment keys at %zu\n", argv[a], p);
                    return 1;
                }
                // as gl_backend.cpp's fs_source makes a state's text
                const gpu::DrawState ds = gpu::fs_live(gpu::fs_normal(gpu::decode_key(d.substr(p + 4, n))));
                std::string text = shader_text::for_gl(gpu::gen_fs_glsl(ds), true, true);
                if (text.compare(0, 12, "#version 430") == 0) text[10] = '5';
                char path[512];
                snprintf(path, sizeof path, "%s/f_%016llx.glsl", argv[2], fnv64(text));
                if (FILE *g = fopen(path, "rb")) fclose(g);
                else if ((g = fopen(path, "wb"))) fwrite(text.data(), 1, text.size(), g), fclose(g), made++;
                states++;
                p += 4 + n;
            }
        }
        printf("%u states, %u shader texts written\n", states, made);
        return 0;
    }
    const char *dir = argv[1];
    int bad = 0;
    // as gl_backend.cpp makes them with deko3d under it: GL 4.6 is what dkgl.cpp answers, so "#version 450" stands
    std::string pass = shader_text::for_gl(gpu::gen_passthrough_vs(), false, true);
    if (!shader_text::passthrough_position(pass)) {
        fprintf(stderr, "shadergen's pass-through shader has changed: shader_text.h doesn't find its position line\n");
        return 1;
    }
    bad += put(dir, true, shader_text::separable_vs(pass), "the pass-through vertex shader (vertices the CPU shaded)");
    // the uber shader's forms, as gl_backend.cpp's k_uber_forms
    static const struct { bool lit; int stages, units; bool fog; } k_forms[] = {
        {false, 2, 1, false}, {false, 2, 1, true}, {false, 2, 3, false}, {false, 2, 3, true}, {false, 6, 1, false},
        {false, 6, 1, true},  {false, 6, 3, false}, {true, 2, 3, true},  {false, 6, 3, true}, {true, 6, 3, true},
    };
    for (const auto &f : k_forms) {
        char what[96];
        snprintf(what, sizeof what, "the uber fragment shader%s: %d stages, %d units%s", f.lit ? " with lighting" : "", f.stages, f.units, f.fog ? ", fog" : "");
        bad += put(dir, false, shader_text::for_gl(gpu::gen_uber_fs(f.lit, f.stages, f.units, f.fog), true, true), what);
    }
    bad += put(dir, true, shader_text::present_vs, "the screens: vertex");
    bad += put(dir, true, shader_text::present_vs_turn, "the screens: vertex, turned");
    bad += put(dir, false, shader_text::present_fs_gpu, "the screens: a display image");
    bad += put(dir, false, shader_text::present_fs_cpu, "the screens: one the CPU made");
    bad += put(dir, false, shader_text::fsr_easu_fs, "the screens: FSR 1, the upscale");
    bad += put(dir, false, shader_text::fsr_rcas_fs, "the screens: FSR 1, the sharpening");
    bad += put(dir, false, shader_text::fsr_light_fs, "the screens: FSR 1, the lighter one");
    for (const auto &f : filter_texts) bad += put(dir, false, shader_text::filter_fs(f.text), f.file);
    bad += put(dir, false, shader_text::overlay_fs, "the menu and frame rate");
    bad += put(dir, false, shader_text::depth_colour_fs, "a depth target as colour: the depth");
    bad += put(dir, false, shader_text::stencil_colour_fs, "a depth target as colour: the stencil");
    bad += put(dir, false, shader_text::alias_fs, "a colour target from another over the same memory");
    bad += put(dir, false, shader_text::zdepth_fs, "dkgl: depth into a depth image");
    bad += put(dir, false, shader_text::zstencil_bytes_fs, "dkgl: a stencil bit, from bytes");
    bad += put(dir, false, shader_text::zstencil_fs, "dkgl: a stencil bit, from a stencil image");
    bad += put(dir, true, banner_text::canvas_vs, "the start screen: its picture, vertex");
    bad += put(dir, false, banner_text::canvas_fs, "the start screen: its picture");
    bad += put(dir, true, banner_text::model_vs, "the start screen: the banner, vertex");
    bad += put(dir, false, banner_text::model_fs, "the start screen: the banner's materials");
    return bad ? 1 : 0;
}
