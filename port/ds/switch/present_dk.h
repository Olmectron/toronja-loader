// The DS's two screens put in the picture by the GPU (deko3d): each screen a texture, each place a layout gives it a quad,
// turned and see-through as the layout says. The 3D picture is drawn again by the GPU, larger (k_scale times the DS's), from the
// polygons the DS's rendering engine drew (Frame3D), and shown where the 2D marked a pixel as the 3D's own. The CPU's scaling
// (main.cpp's blit) is what's left when this can't start. With two DSs at the console (core.h), all of it for both of them.
#pragma once
#include <switch.h>

#include "../ds.h"

namespace dsdk {

struct Quad {
    int screen;      // 0 top, 1 bottom; 2 and 3, the second DS's
    float x, y, w, h;  // where, in a picture of 1280x720 (whatever size it goes out at)
    int turn;        // quarter turns clockwise
    int opacity;     // percent
};

// a DS's: the two screens' pictures (0 top, 1 bottom), each as large as around says, one line after another. aux: how the 3D takes part in each
// pixel (gpu2d_render's), for mixing it again with the larger 3D (null: it isn't)
struct Screens {
    const u32 *px[2], *aux[2];
    ds::Around around[2];
    const ds::Frame3D *f3d;  // its 3D, to be drawn larger (null: none)
    // (the first DS's) what the layout has around the screens: 1280x720 (0xAABBGGRR), behind them or, with its holes, over them. null: nothing. Copied again
    // when its number is another
    const u32 *picture;
    u32 picture_version;
    bool picture_front;
};

// what the presenter took, since it was last asked
struct Stats {
    u64 cpu_ns = 0;      // its own time on the CPU (not waiting)
    u64 gpu_ns = 0;      // the GPU's, from its timestamps, over gpu_frames
    u64 gpu_3d = 0, gpu_whole = 0;  // (of it: the copies and the larger 3D; the screens put together for a filter)
    u32 frames = 0, gpu_frames = 0;
    u64 polys = 0;       // the 3D's polygons drawn larger
};

bool open(NWindow *win, int output_lines = 0);  // false: the CPU presents. output_lines: set_output's
// copies the screens of one DS or two, draws their 3D larger, waits for the display; false: stopped
// overlay: 1280x720 pixels drawn over the picture (null: none), copied again when overlay_version changes
constexpr int k_players = 2;
bool frame(const Screens *players, int n, const Quad *quads, int count, const u32 *overlay = nullptr, u32 overlay_version = 0);
void set_scale(u32 s);  // the 3D picture's size, 1 to 6 times the DS's: from the next frame
u32 scale();
void set_output(int lines);  // the picture sent to a television: 0 as many lines as it has, or 720 to 2160 (output_size.h)
void set_filter(int at);     // of filters::list(): from the next frame
bool filter_refused();       // the last one asked for couldn't be compiled: the picture is as with none
// A picture of the screens for another console (port/switch/share_switch.cpp), both upright and with no filter whatever this console shows:
// asked for before a frame(), there one or two later. screen: 0 the top one (in 400x240), 1 the bottom one (320x240), 2 both (400x480, the
// top one above). captured() is true once for each asked: rgba, its rows from the bottom up, good until the next capture() (null: it couldn't be)
void capture(int screen);
bool captured(const u32 **px, int *w, int *h, int *screen);
Stats take_stats();
// ms of the GPU a picture, since it was last asked: the screens put on the display with their filter, and everything. False: there is none
bool measured(float &filter, float &all);
void close();

}  // namespace dsdk
