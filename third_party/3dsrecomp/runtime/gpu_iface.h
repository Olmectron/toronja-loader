// The GPU entry points the GSP service drives (implemented in runtime/gpu/).
#pragma once
#include "rt.h"

#include <functional>

namespace gpu {
void init();
void process_command_list(u32 paddr, u32 size_bytes);
// while not 0: draws into the colour buffer at this address aren't drawn (gsp.cpp's one eye; the lists' state still applies)
extern u32 g_skip_draws_color;
// while not 0: only the draws into the colour buffer at this address are drawn (One eye drawing a pass after all: the others were)
extern u32 g_only_draws_color;
// gsp.cpp's One eye, a pass it left undrawn that turned out not to be the second eye's: the GPU's state kept (0: at the pass's start,
// 1: after it) and brought back, to run the pass's lists again with every draw drawn
void keep_state(int slot);
void restore_state(int slot);
// for gsp.cpp's One eye: the draws into the colour buffer g_count_draws_color (counted whether drawn or left out), and whether a
// draw's texture lay in g_watch_tex_lo..g_watch_tex_hi (physical addresses; 0: none watched)
extern u32 g_count_draws_color, g_color_draws, g_watch_tex_lo, g_watch_tex_hi;
extern bool g_watch_tex_hit;
extern u64 g_draw_ns;  // time in the draws of the command lists (vtx_draw), for gsp.cpp's report
void memory_fill(u32 start_paddr, u32 end_paddr, u32 value, u32 control);
void display_transfer(u32 in_paddr, u32 out_paddr, u32 in_dims, u32 out_dims, u32 flags);
void invalidate_memory(u32 paddr, u32 size);
void dma_reading(u32 src_paddr, u32 dst_paddr, u32 size);  // before that copy: the GPU's newer pixels to memory (0: no such address)
void dma_written(u32 paddr, u32 size);  // a copy the runtime made itself (GX RequestDma): a definite write
bool save_state(const char *path);
// A high-resolution upright RGBA image of what the framebuffer at fb_paddr shows, if the GPU backend has one
// (called from the UI thread at VBlank).
bool get_display_image_for(u32 fb_paddr, u32 stride, u32 lines, const u32 **rgba, int *w, int *h);
u64 use_display_image(u32 fb_paddr, u32 stride, u32 lines, u64 have,
                      const std::function<void(const u32 *, int, int)> &fn);
void set_trust_invalidations(bool trust);
// Metal internal resolution scale (1-4; 0 without Metal); auto: GPU_SCALE not given (see gpu/gpu.h)
void set_scale(int s);
int scale();
bool scale_is_auto();
float busy();  // fraction of the last ~2 s the GPU spent on our work (0 without Metal)
// Texture filter of the Metal backend: upscales the game's textures once when they are loaded (0 = off,
// the default; GPU_TEX_FILTER=<mode> at launch). Callable from any thread; takes effect at the next draw.
void set_texture_filter(int mode);
int texture_filter_count();                 // modes, including 0 (off)
const char *texture_filter_name(int mode);  // "Off", "Sharp", "Smooth"
// (Metal) clear render targets to transparent after each display transfer from them, before the next draw into
// them (see runtime/gpu/metal.mm)
void set_clear_after_top_transfer(bool on);
// (Metal) the bottom screen's display images with black made transparent (one-screen play)
void set_key_black_bottom(bool on);
void texture_copy(u32 in_paddr, u32 out_paddr, u32 size, u32 in_width_gap, u32 out_width_gap, u32 flags);
#ifdef __WIIU__
void gx2_cpu_will_read(u32 paddr, u32 size);
void gx2_finish_list();  // wait for the GPU to finish what the last command list queued
#endif
}

namespace gpu {
// build step: write the fragment shaders of pipeline lists as .metal files (see runtime/gpu/metal.mm)
int emit_shaders(int argc, char **argv);
}
