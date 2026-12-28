// A game's translated code on a Windows PC (port/switch/game_module.h, the console's): the file is mapped, not read, so that only the
// pages the game runs are in memory, and the system can drop them when it needs the room.
#ifdef _WIN32
#include <windows.h>

#include <cstdio>
#include <cstring>

#include "../switch/game_module.h"
#include "../translator/translate.h"
#include "cpu.h"
#include "rt.h"

extern "C" void rt_jmp_tail(CPU *c, GuestFn f);
extern "C" int rt_interp_step(CPU *c, u32 pc, u32 *next, u32 *aux);

// one instruction by the interpreter, for the code (translator/emit_x64.cpp's step)
extern "C" void rt_step(CPU *c, u32 pc) {
    u32 next, aux;
    if (rt_interp_step(c, pc, &next, &aux) == 5) rt_undefined(c, pc, aux);
}

namespace game_module {
namespace {

u8 *view;  // the whole file: the image is after its first 4 KB
const u32 *unwind_table;

std::wstring wide(const std::string &s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), s.size(), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), s.size(), w.data(), w.size());
    return w;
}

bool check(const Header &h, const std::string &path, std::string &why) {
    if (memcmp(h.magic, "3DSNXMOD", 8)) return why = path + " isn't a game's code file", false;
    if (h.version != k_version || h.interface_hash != RECOMP_INTERFACE_HASH || h.translator != translator::k_translator)
        return why = path + " was made for another version of Toronja Loader: make it again", false;
    return true;
}

}  // namespace

bool usable(const std::string &dir, std::string &why) {
    Header h = {};
    const std::string path = dir + "/code.nxm";
    FILE *f = _wfopen(wide(path).c_str(), L"rb");
    if (!f) return why = "no " + path, false;
    const bool whole = fread(&h, sizeof h, 1, f) == 1;
    fclose(f);
    if (!whole) return why = path + " is cut short", false;
    if (!check(h, path, why)) return false;
    u64 size = 0, hash = fnv(nullptr, 0);
    static u8 buf[1 << 16];
    if ((f = _wfopen(wide(dir + "/code.bin").c_str(), L"rb"))) {
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0; size += n) hash = fnv(buf, n, hash);
        fclose(f);
    }
    if (size != h.code_size || hash != h.code_hash) return why = path + " was made from another code.bin: make it again", false;
    return true;
}

void unload() {
    if (!view) return;
    RtlDeleteFunctionTable((PRUNTIME_FUNCTION)unwind_table);
    UnmapViewOfFile(view), view = nullptr;
}

bool load(const std::string &dir, std::string &why) {
    const std::string path = dir + "/code.nxm";
    const HANDLE file = CreateFileW(wide(path).c_str(), GENERIC_READ | GENERIC_EXECUTE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return why = "no " + path, false;
    LARGE_INTEGER length = {};
    GetFileSizeEx(file, &length);
    const HANDLE map = CreateFileMappingW(file, nullptr, PAGE_EXECUTE_WRITECOPY, 0, 0, nullptr);
    CloseHandle(file);
    u8 *const v = map ? (u8 *)MapViewOfFile(map, FILE_MAP_COPY | FILE_MAP_EXECUTE, 0, 0, 0) : nullptr;
    if (!v) why = "Windows can't map " + path + " (error " + std::to_string(GetLastError()) + ")";
    if (map) CloseHandle(map);
    if (!v) return false;
    auto fail = [&](const char *what) { return UnmapViewOfFile(v), why = path + what, false; };
    Header h;
    if ((u64)length.QuadPart < 0x1000) return fail(" is cut short");
    memcpy(&h, v, sizeof h);
    if (!check(h, path, why)) return UnmapViewOfFile(v), false;
    const u64 size = h.image_size;
    if ((u64)length.QuadPart != 0x1000 + size || h.text_size > h.data_at || h.data_at >= size || h.relr_at + h.relr_size > size ||
        h.table_at + sizeof(Table) > size || h.table_at < h.data_at || h.unwind_at + 24 > size)
        return fail(" is damaged");
    u8 *const to = v + 0x1000;
    // the addresses, for where it is (DT_RELR: an address, then bitmaps of the 63 words after it)
    u64 *w = nullptr;
    const u64 *const end = (const u64 *)(to + h.relr_at + h.relr_size);
    for (const u64 *r = (const u64 *)(to + h.relr_at); r < end; r++) {
        u64 e = *r;
        if (!(e & 1)) {
            if (e < h.data_at || e + 8 > size) return fail(" is damaged (its addresses)");
            w = (u64 *)(to + e), *w++ += (u64)to;
        } else {
            for (int k = 0; (e >>= 1); k++)
                if (e & 1) {
                    if ((u8 *)(w + k + 1) > to + size) return fail(" is damaged (its addresses)");
                    w[k] += (u64)to;
                }
            w += 63;
        }
    }
    Table *const t = (Table *)(to + h.table_at);
    void *const imports[k_imports] = {(void *)&rt_dispatch, (void *)&rt_svc, (void *)&rt_preempt, (void *)&rt_undefined, (void *)&rt_jmp_tail, (void *)&rt_step};
    memcpy(t->imports, imports, sizeof imports);
    if (t->got_mem_at < h.data_at || t->got_mem_at + 8 > size || t->got_flag_at < h.data_at || t->got_flag_at + 8 > size) return fail(" is damaged (its table)");
    *(void **)(to + t->got_mem_at) = (void *)&g_mem;
    *(void **)(to + t->got_flag_at) = (void *)&rt_preempt_flag;
    DWORD was;
    if (!VirtualProtect(v, 0x1000 + h.text_size, PAGE_EXECUTE_READ, &was) || !VirtualProtect(to + h.text_size, h.data_at - h.text_size, PAGE_READONLY, &was) ||
        !VirtualProtect(to + h.data_at, size - h.data_at, PAGE_WRITECOPY, &was))
        return fail(": Windows doesn't let it run");
    unwind_table = (const u32 *)(to + h.unwind_at);
    RtlAddFunctionTable((PRUNTIME_FUNCTION)unwind_table, 2, (DWORD64)to);
    view = v;

    set_game_code((const GuestEntry *)t->entries, *(const u32 *)t->entry_count);
    if (t->cros && t->cro_count) set_game_cros((const GuestCro *)t->cros, *(const u32 *)t->cro_count, t->has_static_module && *(const u32 *)t->has_static_module);
    if (t->classes && t->class_count) set_game_classes((const GuestClass *)t->classes, *(const u32 *)t->class_count);
    LOG("[module] %s: %.1f MB at %p, %u entries\n", path.c_str(), size / 1e6, to, *(const u32 *)t->entry_count);
    return true;
}

}  // namespace game_module
#endif

void *desktop_code_memory(size_t size) { return VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE); }
