// The picture's filters, compiled (filters.h)
#include "filters.h"

#include <malloc.h>

#include <map>

// from the build (tools/switch/gba_files.py)
struct GbxFilter {
    const u8 *dksh;
    u32 size;
};
extern "C" {
extern const GbxFilter gbx_filters[];  // in the order of filter_texts
extern const char gbx_filter_head[], gbx_filter_tail[];
// the program's shader compiler, if it was built with one. On the Switch 2 it runs on a thread of its own
__attribute__((weak)) int uam_compile_mem(int vertex, const char *glsl, void **data, unsigned *size);
}

namespace gbxdk {
namespace {
constexpr const char *k_kept = "sdmc:/3ds-nx/gba/filters-compiled";
std::map<std::string, Code> codes;  // of the card's, by their file

struct Job {
    const char *text;
    void *data = nullptr;
    unsigned size = 0;
};
void compile(void *p) {
    Job &j = *(Job *)p;
    if (!uam_compile_mem(0, j.text, &j.data, &j.size)) j.data = nullptr;
}
}  // namespace

const Code &filter_code(int at) {
    static Code own;
    const std::vector<filters::Filter> &l = filters::list();
    if (at < filters::PLAIN || at >= (int)l.size()) return own = {};
    const filters::Filter &f = l[(size_t)at];
    if (f.own >= 0) return own = {gbx_filters[f.own].dksh, gbx_filters[f.own].size, true};
    return codes[f.file];
}
bool filter_waits(int at) { return at >= filters::PLAIN && !filter_code(at).dksh && !filter_code(at).tried; }
bool filter_ready(int at) {
    if (at < filters::PLAIN || filter_code(at).dksh) return true;
    if (filter_code(at).tried) return false;
    const filters::Filter &f = filters::list()[(size_t)at];
    Code &code = codes[f.file];
    code.tried = true;
    const std::string text = gbx_filter_head + f.text + gbx_filter_tail;
    u64 h = 0xcbf29ce484222325ull;
    for (const char c : text) h = (h ^ (u8)c) * 0x100000001b3ull;
#ifdef __SWITCH2__
    const char *const kind = "2";
#else
    const char *const kind = "1";
#endif
    char name[64];
    snprintf(name, sizeof name, "/%016llx-%s.dksh", (unsigned long long)h, kind);
    std::string kept = filters::read(std::string(k_kept) + name);
    if (kept.size() < 256 || memcmp(kept.data(), "DKSH", 4)) {
        if (!uam_compile_mem) return false;
        const u64 t0 = armGetSystemTick();
        Job j{text.c_str()};
        Thread t;  // (the compiler recurses: it needs more stack than this thread has)
        if (R_FAILED(threadCreate(&t, compile, &j, nullptr, 8u << 20, 0x2c, -2))) return false;
        if (R_SUCCEEDED(threadStart(&t))) threadWaitForExit(&t);
        threadClose(&t);
        fprintf(stderr, "[filter] %s: %s in %.2f s\n", f.file.c_str(), j.data ? "compiled" : "NOT compiled", armTicksToNs(armGetSystemTick() - t0) / 1e9);
        if (!j.data) return false;
        kept.assign((const char *)j.data, j.size), free(j.data);
        mkdir(k_kept, 0777);
        filters::write(std::string(k_kept) + name, kept.data(), kept.size());
    }
    u8 *const p = (u8 *)memalign(256, kept.size());
    if (!p) return false;
    memcpy(p, kept.data(), kept.size());
    code.dksh = p, code.size = (u32)kept.size();
    return true;
}
}  // namespace gbxdk
