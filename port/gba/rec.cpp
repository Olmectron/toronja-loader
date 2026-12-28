#include "rec.h"

#include <algorithm>

#ifdef __SWITCH__
#include <switch.h>
#ifdef __SWITCH2__
#include <kaihen.h>  // (its provider of libnx's Jit, kaihen-jit.o, linked in by the build)
#endif
#else
#include <sys/mman.h>
#endif

namespace gbx {

// Memory for code is asked of the system once and kept for the whole program: a game after another uses it, and several at a time (linked
// ones) a part each, one after another. A second piece only when the first is full.
static CodeMem kept[4];
static size_t taken[4];  // up to where each is used
static std::vector<std::pair<size_t, size_t>> parts[4];  // the ones in use: from, to
static bool code_ask(CodeMem &k, [[maybe_unused]] int which, size_t size) {
#ifdef __SWITCH__
    static Jit jits[4];
    Jit &jit = jits[which];
    const Result rc = jitCreate(&jit, size);
    if (R_FAILED(rc)) return log("[rec] no %u MB for code (jitCreate: %08x)\n", (unsigned)(size >> 20), (unsigned)rc), false;
#ifdef __SWITCH2__
    k.mode = 2;
#else
    k.mode = jit.type == JitType_CodeMemory ? 0 : 1;
#endif
    k.rw = (u8 *)jitGetRwAddr(&jit), k.rx = (u8 *)jitGetRxAddr(&jit), k.host = &jit;
    const Result rc2 = jitTransitionToExecutable(&jit);
    log("[rec] code memory: %u MB, type %d, executable %08x\n", (unsigned)(size >> 20), (int)jit.type, (unsigned)rc2);
    if (R_FAILED(rc2)) return jitClose(&jit), k = CodeMem(), false;
#else
    void *p = mmap(nullptr, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) return false;
    k.rw = k.rx = (u8 *)p;
#endif
    k.size = size;
    return true;
}
bool code_alloc(CodeMem &m) {  // all that is left of a piece, if it's enough; code_keep gives back what isn't needed
    for (int i = 0; i < 4; i++) {
        CodeMem &k = kept[i];
        if (!k.rw && !code_ask(k, i, 64u << 20) && !code_ask(k, i, 40u << 20) && !code_ask(k, i, 24u << 20)) return false;
        if (k.size - taken[i] < 20u << 20) continue;
        m = k, m.from = taken[i], m.piece = i;
        m.rw += m.from, m.rx += m.from, m.size -= m.from;
        taken[i] = k.size, parts[i].push_back({m.from, k.size});
        return true;
    }
    return false;
}
void code_keep(CodeMem &m, size_t size) {
    size = (size + 0xffff) & ~(size_t)0xffff;
    if (size >= m.size || taken[m.piece] != m.from + m.size) return;
    m.size = size, taken[m.piece] = m.from + size;
    for (auto &p : parts[m.piece])
        if (p.first == m.from) p.second = m.from + size;
}
void code_free(CodeMem &m) {
    if (m.rw) {
        auto &v = parts[m.piece];
        size_t &top = taken[m.piece];
        for (size_t i = v.size(); i--;)
            if (v[i].first == m.from) v.erase(v.begin() + (long)i);
        top = 0;
        for (const auto &p : v) top = std::max(top, p.second);
    }
    m = CodeMem();
}
bool code_alone() { return kept[0].rw && kept[0].mode == 1; }
void code_quit() {
    for (int i = 0; i < 4; i++) {
        if (!kept[i].rw) continue;
#ifdef __SWITCH__
        jitClose((Jit *)kept[i].host);
#else
        munmap(kept[i].rw, kept[i].size);
#endif
        kept[i] = CodeMem(), taken[i] = 0, parts[i].clear();
    }
}
void code_begin(CodeMem &m) {
#ifdef __SWITCH__
    if (m.mode == 1) jitTransitionToWritable((Jit *)m.host);
#endif
    (void)m;
}
void code_end(CodeMem &m, size_t at, size_t n) {
#ifdef __SWITCH__
    if (m.mode == 1) {  // (libnx flushes no cache on this path)
        armDCacheFlush(m.rw + at, n);
        jitTransitionToExecutable((Jit *)m.host);
        armICacheInvalidate(m.rx + at, n);
        return;
    }
#ifdef __SWITCH2__
    const KaihenJitRange r = {m.from + at, n};
    const Result rc = kaihenJitPublishRanges((Jit *)m.host, &r, 1);  // (and this thread's instruction cache)
    static int told;
    if (R_FAILED(rc) && told++ < 4) log("[rec] kaiHEN didn't take the code: %08x\n", (unsigned)rc);
    return;
#endif
    armDCacheFlush(m.rw + at, n);
    armICacheInvalidate(m.rx + at, n);
#else
    __builtin___clear_cache((char *)m.rx + at, (char *)m.rx + at + n);
#endif
}

void code_here(const CodeMem &m, size_t n) {
#ifdef __SWITCH__
    armICacheInvalidate(m.rx, n);
#else
    __builtin___clear_cache((char *)m.rx, (char *)m.rx + n);
#endif
}

std::vector<u32> learned_read(const std::string &path, u32 id) {
    std::vector<u32> v;
    FILE *f = path.empty() ? nullptr : fopen(path.c_str(), "rb");
    if (!f) return v;
    u32 head[2];
    if (fread(head, 4, 2, f) == 2 && head[0] == id && head[1] < 1u << 20) {
        v.resize(head[1]);
        if (fread(v.data(), 4, v.size(), f) != v.size()) v.clear();
    }
    fclose(f);
    return v;
}
void learned_write(const std::string &path, u32 id, const std::vector<u32> &keys) {
    if (path.empty()) return;
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return;
    const u32 head[2] = {id, (u32)keys.size()};
    fwrite(head, 4, 2, f), fwrite(keys.data(), 4, keys.size(), f);
    fclose(f);
}

}  // namespace gbx
