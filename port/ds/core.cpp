// This copy of the runtime's functions, for what runs it (core.h)
#include "core.h"
#include "dsi.h"

#ifdef DS_SEAT
#define DS_CORE ds_core_2
#else
#define DS_CORE ds_core_1
#endif

using namespace ds;

extern "C" const void *DS_CORE() {
    static const Core table = {
#ifdef DS_SEAT
        DS_SEAT,
#else
        0,
#endif
        reset,
#ifdef DS_RECOMP
        recomp_frame,
#else
        run_frame,
#endif
        save_flush, gpu2d_capture, gpu2d_render,
        [](Share2D &s, const Frame2D &f, u32 *const out[2], u32 *const aux[2]) { s.begin(f, out, aux); },
        [](Share2D &s, bool a_first) { s.work(a_first); },
        [](Share2D &s) { s.end(); },
        gpu3d_help, [](Ds &d) { gpu3d_line(d, 0); }, gpu3d_snapshot, wifi_says, wifi_log, wifi_quit,
#ifdef DS_JIT
        jit_stats, jit_quit, &jit_wanted,
#else
        [](Ds &) {}, [](Ds &) {}, nullptr,
#endif
        dsi_load,
    };
    return &table;
}
