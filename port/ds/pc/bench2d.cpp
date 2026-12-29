// The 2D alone, over frames kept by dsrun (DS_F2D): how long each takes and a sum of its pictures, to compare two versions of gpu2d.cpp.
//     bench2d <x> <y> <times> <frame.f2d>...     (x, y: how much of the game past the top screen's edges, 44 and 48 at most;
// built with gpu2d.cpp; B2D_REMEMBER=1: with what is past them remembered)
#include "../ds.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
using namespace ds;

int main(int argc, char **argv) {
    if (argc < 5) return 1;
    static u32 o[2][k_most_px], x[2][k_most_px];
    u32 *const op[2] = {o[0], o[1]}, *const xp[2] = {x[0], x[1]};
    const Around ar{atoi(argv[1]), atoi(argv[2])};
    const int times = atoi(argv[3]);
    for (int i = 4; i < argc; i++) {
        auto f = std::make_unique<Frame2D>();
        FILE *in = fopen(argv[i], "rb");
        if (!in || fread((void *)f.get(), sizeof *f, 1, in) != 1) return 2;
        fclose(in);
        f->around[0] = ar;
        if (const char *r = getenv("B2D_REMEMBER")) f->remember[0] = f->remember[1] = atoi(r);
        double best = 1e9, sum_ms = 0;
        u64 h = 0xcbf29ce484222325ull;
        for (int k = 0; k < times; k++) {
            const auto t0 = std::chrono::steady_clock::now();
            gpu2d_render(*f, op, xp);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            best = std::min(best, ms), sum_ms += ms;
        }
        for (int s = 0; s < 2; s++)
            for (int p = 0; p < f->around[s].w() * f->around[s].h(); p++) {
                h = (h ^ o[s][p]) * 0x100000001b3ull;
                if ((o[s][p] >> 24) != 0xff) h = (h ^ x[s][p]) * 0x100000001b3ull;  // (the 3D's part in it)
            }
        printf("%s: %.2f ms (%.2f at best); 3D %d%s; sum %016llx\n", argv[i], sum_ms / times, best, (int)f->has3d, f->deep3d ? ", a scene" : "", (unsigned long long)h);
    }
}
