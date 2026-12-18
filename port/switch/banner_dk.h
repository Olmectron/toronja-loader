// The start screen drawn by the GPU, through deko3d (banner_dk.cpp): the screen's own picture as a texture, and the game's 3D banner
// over it, its vertices placed and lit by the CPU (banner3d.h) and its materials evaluated by a fragment shader. Sixty frames a
// second where the software drawing gave about forty-five (first Switch, measured 2026-12-10).
//
// Only in a build with the deko3d renderer in it. launch_switch.cpp declares these weak (NX_BANNER_DK_WEAK): where they are not
// linked they are null, and the banner is drawn in software as before.
#pragma once

#include <cstdint>

namespace banner3d {
struct Model;
struct Frame;
}  // namespace banner3d

#ifdef NX_BANNER_DK_WEAK
#define NX_BANNER_DK_API __attribute__((weak))
#else
#define NX_BANNER_DK_API
#endif

extern "C" {
// A device of its own and the window's images. false: nothing is left open, and the window is free for another way to draw.
bool nx_banner_dk_open(void *native_window) NX_BANNER_DK_API;
// The banner to draw from now on (its textures and materials go to the GPU), or null. It must outlive nx_banner_dk_close.
bool nx_banner_dk_model(const banner3d::Model *model) NX_BANNER_DK_API;
// One frame, shown at the display's next refresh. canvas: the screen's picture, 1280x720 pixels of 0xAABBGGRR, the top row first, or
// null for the one given before. frame: the model's vertices as banner3d::Render fills them for a picture of w x h, drawn at x, y of
// the screen; null: no banner. false: the GPU refused something (it is in the log), and the caller should close and draw in software.
bool nx_banner_dk_frame(const std::uint32_t *canvas, const banner3d::Frame *frame, int x, int y, int w, int h) NX_BANNER_DK_API;
// Everything closed, the window free again (the game's own renderer takes it next).
void nx_banner_dk_close() NX_BANNER_DK_API;
// (Switch 2, banner_gl.cpp) after nx_banner_dk_close: the EGL display terminated too, the GPU let go for a renderer that isn't OpenGL
void nx_banner_gl_release() NX_BANNER_DK_API;
}
