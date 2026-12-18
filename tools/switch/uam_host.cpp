// The PC's shader compiler for the deko3d build: third_party/uam (the same sources the console's build compiles in, with 3ds-nx's
// changes) behind uam's own command line, as far as dk_shaders.py uses it:
//
//     uam_host -s vert|frag -o out.dksh in.glsl
//     uam_host --id                                  what uam_id() says (dk_shaders.py keeps it beside what it compiled)
//
// devkitPro's uam.exe was used before. The console compares what its compiler makes with what the PC's made (dkgl.cpp's compiler
// check), so both have to be built from one source: 3ds-nx's uam no longer dual-issues (nv50_ir_target_gm107.cpp), devkitPro's does.
#include <cstdio>
#include <cstring>
#include <string>

extern "C" int uam_compile_file(int vertex, const char *glsl, const char *dksh_path);
extern "C" const char *uam_id(void);

static bool read_file(const char *path, std::string &text) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    char buf[8192];
    size_t n;
    text.clear();
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
    fclose(f);
    return true;
}

// uam_host --batch list.txt: every line "<vert|frag> <in.glsl> <out.dksh>" (tab-separated), in one process. Starting a process for
// each shader cost far more than compiling it: a game's 11174 took 35 minutes on 8 threads one process each (2026-12-06). A line
// that fails prints "FAIL <in.glsl>"; dk_shaders.py compiles those again one at a time for their messages.
static int batch(const char *list) {
    std::string all;
    if (!read_file(list, all)) {
        fprintf(stderr, "can't open %s\n", list);
        return 2;
    }
    int failed = 0;
    size_t at = 0;
    while (at < all.size()) {
        size_t end = all.find('\n', at);
        if (end == std::string::npos) end = all.size();
        std::string line = all.substr(at, end - at);
        at = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t t1 = line.find('\t'), t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        const std::string stage = line.substr(0, t1), in = line.substr(t1 + 1, t2 - t1 - 1), out = line.substr(t2 + 1);
        std::string text;
        if (!read_file(in.c_str(), text) || !uam_compile_file(stage == "vert", text.c_str(), out.c_str())) {
            printf("FAIL %s\n", in.c_str());
            fflush(stdout);
            failed++;
        }
    }
    return failed ? 1 : 0;
}

int main(int argc, char **argv) {
    const char *stage = nullptr, *out = nullptr, *in = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--id")) {
            printf("%s\n", uam_id());
            return 0;
        }
        if (!strcmp(argv[i], "--batch") && i + 1 < argc) return batch(argv[i + 1]);
        if (!strcmp(argv[i], "-s") && i + 1 < argc) stage = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
        else in = argv[i];
    }
    if (!stage || !out || !in || (strcmp(stage, "vert") && strcmp(stage, "frag"))) {
        fprintf(stderr, "uam_host -s vert|frag -o out.dksh in.glsl\n");
        return 2;
    }
    std::string text;
    if (!read_file(in, text)) {
        fprintf(stderr, "can't open %s\n", in);
        return 2;
    }
    if (!uam_compile_file(!strcmp(stage, "vert"), text.c_str(), out)) {
        fprintf(stderr, "%s: compile failed\n", in);
        return 1;
    }
    return 0;
}
