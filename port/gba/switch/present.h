// The game's pictures on the display, by the GPU (deko3d; drako3d on the Switch 2), and the menus over them.
#pragma once
#include <switch.h>

namespace gbxdk {

constexpr int k_w = 1280, k_h = 720;  // the menus' picture
constexpr int k_panes = 4, k_most_w = 640, k_most_h = 360;

enum Size {
    SIZE_FULL,          // as large as fits
    SIZE_WHOLE,         // whole multiples of its pixels
    SIZE_WHOLE_MORE,    // the next whole multiple, its edges cut
    SIZE_FILL,          // all of the display, its edges cut
    SIZE_2X, SIZE_3X, SIZE_4X,
    k_sizes
};
enum Layout { LAYOUT_AUTO, LAYOUT_BESIDE, LAYOUT_ABOVE, k_layouts };  // two pictures

struct Box {
    int x, y, w, h;  // of k_w x k_h
};
// the player's picture around the game (port/switch/picture.h)
struct Around {
    const u32 *px = nullptr;  // k_w x k_h, 0xAABBGGRR; none
    u32 version = 0;          // copied again only when this changes
    bool front = false;       // laid over the game: it is seen through its holes
    int holes = 0;            // where the game goes, the largest first; none: where it would without the picture
    Box hole[k_panes] = {};
};
struct Look {
    int size = SIZE_FULL, layout = LAYOUT_AUTO;
    int filter = 0;          // filters.h's list
    float before = 0;        // how much of the picture before is mixed in
    float grid = 0;          // how dark the lines between the pixels are (the plain filters)
    Around around;
    float shape = 0;         // the pictures' width by their height; 0: their own
};
struct Pane {
    const u32 *px = nullptr;  // 0xAABBGGRR, at most k_most_w x k_most_h
    int w = 0, h = 0;
};

bool open(NWindow *win);
// shows the n pictures, waiting for the display's turn. over: k_w x k_h of the same, laid over them (null: none), copied again only when
// over_version changes. False: the GPU stopped
bool frame(const Look &look, const Pane *panes, int n, const u32 *over, u32 over_version);
float measured();  // ms of the GPU a picture, the last ones' mean; 0: not known yet
void close();

}  // namespace gbxdk
