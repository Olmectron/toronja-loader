// A game's recompiled code in a file of its own (games/<game>/code.nxm, made by tools/switch/make_module.py), for the NRO that has no
// game inside (tools/switch/build_switch.py --universal). docs/universal-nro.md has the why.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace game_module {

// the file: this header in its first 4 KB, then the image as it is in memory, linked at address 0
struct Header {
    char magic[8];             // "3DSNXMOD"
    uint32_t version;          // k_version
    uint32_t interface_hash;   // of cpu.h, the structures both sides share: a module made for another layout is refused
    uint64_t image_size;       // page aligned
    uint64_t text_size;        // [0, text_size) runs; [text_size, data_at) is read; [data_at, image_size) is written
    uint64_t data_at;
    uint64_t relr_at, relr_size;   // the addresses to fix (DT_RELR)
    uint64_t table_at;         // the Table below
    uint64_t code_size, code_hash;  // of the code.bin it was made from (FNV-1a, 64 bits)
    uint32_t translator;       // translator::k_translator when port/translator made it, 0 from make_module.py
#ifdef TRANSLATOR_X64
    uint64_t unwind_at;        // two of Windows' RUNTIME_FUNCTION
#endif
};
#ifdef TRANSLATOR_X64
constexpr uint32_t k_version = 101, k_imports = 6;  // x86-64 code
#else
constexpr uint32_t k_version = 1, k_imports = 5;
#endif

inline uint64_t fnv(const uint8_t *p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
    for (size_t k = 0; k < n; k++) h = (h ^ p[k]) * 0x100000001b3ull;
    return h;
}

// what the two sides give each other, inside the image (make_module.py's stubs)
struct Table {
    const void *entries, *entry_count, *cros, *cro_count, *classes, *class_count, *has_static_module;  // the module's; null: it has none
    void *imports[k_imports];  // the runtime's rt_dispatch, rt_svc, rt_preempt, rt_undefined, rt_jmp_tail; and rt_step (x86-64)
    uint64_t got_mem_at, got_flag_at;  // where the module keeps the addresses of g_mem and rt_preempt_flag: the runtime's go there
};

// Whether <dir>/code.nxm is one this NRO can load, made from the code.bin beside it; if not, why
bool usable(const std::string &dir, std::string &why);

// Loads <dir>/code.nxm (a usable one), makes it executable and hands its tables to the runtime. False with what went wrong in `why`.
// The module stays until the process ends, or until unload(), before the Homebrew loader starts another program in it.
bool load(const std::string &dir, std::string &why);

void unload();  // the code out of memory: only when nothing of the game runs any more

}  // namespace game_module
