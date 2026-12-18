// Added for 3ds-nx (not part of uam): the compiler as a library, for a program that compiles its shaders on the console while it runs
// (port/switch/dkgl.cpp's compile thread), in place of uam's command line (main.cpp, left out).
#include "compiler_iface.h"

extern bool g_uam_keep_frontend;  // compiler_iface.cpp

extern "C" int uam_compile_file(int vertex, const char *glsl, const char *dksh_path) {
    g_uam_keep_frontend = true;  // (Mesa's built-in functions and types made once, kept for every shader after)
    DekoCompiler compiler{vertex ? pipeline_stage_vertex : pipeline_stage_fragment};
    if (!compiler.CompileGlsl(glsl)) return 0;
    compiler.OutputDksh(dksh_path);
    return 1;
}

// the same, the .dksh's bytes into memory (malloc'd: the caller frees them)
extern "C" int uam_compile_mem(int vertex, const char *glsl, void **data, unsigned *size) {
    g_uam_keep_frontend = true;
    DekoCompiler compiler{vertex ? pipeline_stage_vertex : pipeline_stage_fragment};
    if (!compiler.CompileGlsl(glsl)) return 0;
    std::string out;
    compiler.OutputDkshMem(out);
    *data = malloc(out.size());
    if (!*data) return 0;
    memcpy(*data, out.data(), out.size());
    *size = (unsigned)out.size();
    return 1;
}

// (3ds-nx) what this compiler is: a folder of shaders it compiled says so (dk_shaders.py's uam_id.txt, dkgl.cpp's card folder), and one
// made by another is set aside. Changed whenever a change here changes what comes out.
extern "C" const char *uam_id(void) { return "uam 1.1.0, 3ds-nx 3 (no dual issue, Mesa 24 stalls)"; }

// (3ds-nx) switches for a test of the Maxwell scheduling (nv50_ir_target_gm107.cpp's g_uam_gm107_test): 0 in every normal compile
namespace nv50_ir { extern int g_uam_gm107_test; }
extern "C" void uam_set_test(int flags) { nv50_ir::g_uam_gm107_test = flags; }
