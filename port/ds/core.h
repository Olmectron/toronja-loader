// The DS's runtime as what runs it calls it, for more than one DS at a console. Much of it keeps its state in variables of the program, which
// is what a console with one DS wants. So a second DS is a second copy of the same sources, compiled as a namespace of its own (the build
// tools: -Dds=ds2 -DDS_SEAT=1), and this table is each copy's functions. The first copy's are called by their names too: with one DS nothing
// goes through here.
//
// The two copies' types are the same text, so what is one's is taken as the other's (the programs are built without strict aliasing).
#pragma once
#include "ds.h"

namespace ds {

struct Core {
    int seat;  // 0: player 1's
    void (*reset)(Ds &);
    void (*run_frame)(Ds &);
    void (*save_flush)(Ds &);
    void (*capture)(Ds &);  // gpu2d_capture
    void (*render)(const Frame2D &, u32 *const out[2], u32 *const aux[2]);
    void (*lines_begin)(Share2D &, const Frame2D &, u32 *const out[2], u32 *const aux[2]);
    void (*lines_work)(Share2D &, bool a_first);
    void (*lines_end)(Share2D &);
    void (*help3d)();
    void (*finish3d)(Ds &);  // (the 3D picture being drawn on another thread, waited for)
    const Frame3D *(*snapshot)(u32 serial);
    std::string (*wifi_says)(Ds &);
    void (*wifi_log)(Ds &);
    void (*wifi_quit)();
    void (*jit_stats)(Ds &);
    void (*jit_quit)(Ds &);
    bool *jit_wanted;
    bool (*dsi_load)(Ds &, std::string *);  // (dsi.h)
};
constexpr int k_seats = 2;

}  // namespace ds

extern "C" const void *ds_core_1();
extern "C" const void *ds_core_2();
namespace ds {
inline const Core &core(int seat) { return *(const Core *)(seat ? ds_core_2() : ds_core_1()); }
}
