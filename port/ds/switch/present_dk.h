// The DS's two screens put in the picture by the GPU (deko3d): each screen a texture, each place a layout gives it a quad,
// turned and see-through as the layout says. The 3D picture is drawn again by the GPU, larger (k_scale times the DS's), from the
// polygons the DS's rendering engine drew (Frame3D), and shown where the 2D marked a pixel as the 3D's own. The CPU's scaling
// (main.cpp's blit) is what's left when this can't start.
#pragma once
#include <switch.h>

#include "../ds.h"

namespace dsdk {

struct Quad {
    int screen;      // 0 top, 1 bottom
    int x, y, w, h;  // where, in the 1280x720 picture
    int turn;        // quarter turns clockwise
    int opacity;     // percent
};

// what the presenter took, since it was last asked
struct Stats {
    u64 cpu_ns = 0;      // its own time on the CPU (not waiting)
    u64 gpu_ns = 0;      // the GPU's, from its timestamps, over gpu_frames
    u32 frames = 0, gpu_frames = 0;
    u64 polys = 0;       // the 3D's polygons drawn larger
};

bool open(NWindow *win);  // false: the CPU presents
// copies the screens, draws the 3D larger (f3d: null for none), waits for the display; false: stopped
// aux: how the 3D takes part in each pixel (gpu2d_render's), for mixing it again with the larger 3D
// overlay: 1280x720 pixels drawn over the picture (null: none), copied again when overlay_version changes
bool frame(const u32 (*screens)[256 * 192], const u32 (*aux)[256 * 192], const Quad *quads, int count, const ds::Frame3D *f3d,
           const u32 *overlay = nullptr, u32 overlay_version = 0);
void set_scale(u32 s);  // the 3D picture's size, 1 to 6 times the DS's: from the next frame
u32 scale();
Stats take_stats();
void close();

}  // namespace dsdk
