// A game's code loaded from the card (game_module.h): read whole, its addresses fixed, then mapped as code by the system.
//   Switch: the calls hbloader maps a NRO with (svcMapProcessCodeMemory, svcSetProcessMemoryPermission), through the handle of this
//     process hbloader gives. Atmosphere allows them.
//   Switch 2: the game's process may not make those calls; kaiHEN's ldr:ro does it (its command 65017, "map an image": code and data
//     in one piece, each range with its permission).
#ifdef RECOMP_UNIVERSAL
#include "game_module.h"

#include <switch.h>

#include <malloc.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "../translator/translate.h"
#include "cpu.h"
#include "rt.h"

extern "C" void rt_jmp_tail(CPU *c, GuestFn f);

namespace game_module {
namespace {

struct Range {  // kaiHEN's KaihenJitImageRange
    u64 offset, size;
    u32 permission, reserved;
};

std::string hex(const char *what, Result rc) {
    char b[96];
    snprintf(b, sizeof b, "%s: result %08x", what, (unsigned)rc);
    return b;
}

#ifdef __SWITCH2__
Result map_image(u8 *to, u8 *from, u64 size, const Range *r, u32 n, const char **what) {
    *what = "kaiHEN's ldr:ro";
    const Handle session = smGetServiceOverride(smEncodeName("ldr:ro"));
    if (session == INVALID_HANDLE) return MAKERESULT(Module_Libnx, LibnxError_NotFound);
    Service ro;
    serviceCreate(&ro, session);
    ro.own_handle = 0;
    const struct { u64 pid, to, from, size, count; } in = {0, (u64)to, (u64)from, size, n};
    *what = "kaiHEN's image mapping";
    return serviceDispatchIn(&ro, 65017, in, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In},
                             .buffers = {{r, n * sizeof *r}}, .in_send_pid = true);
}
void unmap_image(u8 *to, u8 *from, u64 size) {
    const Handle session = smGetServiceOverride(smEncodeName("ldr:ro"));
    if (session == INVALID_HANDLE) return;
    Service ro;
    serviceCreate(&ro, session);
    ro.own_handle = 0;
    const struct { u64 pid, to, from, size; } in = {0, (u64)to, (u64)from, size};
    const Result rc = serviceDispatchIn(&ro, 65011, in, .in_send_pid = true);
    if (R_FAILED(rc)) LOG("[module] the game's code stays mapped: %08x\n", rc);
}
#else
void unmap_image(u8 *to, u8 *from, u64 size) {
    if (to == from) return;
    const Result rc = svcUnmapProcessCodeMemory(envGetOwnProcessHandle(), (u64)to, (u64)from, size);
    if (R_FAILED(rc)) LOG("[module] the game's code stays mapped: %08x\n", rc);
}
Result map_image(u8 *to, u8 *from, u64 size, const Range *r, u32 n, const char **what) {
    if (to == from) return 0;
    const Handle self = envGetOwnProcessHandle();
    *what = "the process handle and calls hbloader gives";
    if (self == INVALID_HANDLE || !envIsSyscallHinted(0x73) || !envIsSyscallHinted(0x77))
        return MAKERESULT(Module_Libnx, LibnxError_JitUnavailable);
    *what = "svcMapProcessCodeMemory";
    Result rc = svcMapProcessCodeMemory(self, (u64)to, (u64)from, size);
    for (u32 k = 0; k < n && R_SUCCEEDED(rc); k++) {
        *what = "svcSetProcessMemoryPermission";
        rc = svcSetProcessMemoryPermission(self, (u64)to + r[k].offset, r[k].size, r[k].permission);
        if (R_FAILED(rc)) svcUnmapProcessCodeMemory(self, (u64)to, (u64)from, size);
    }
    return rc;
}
#endif

u8 *mapped_to, *mapped_from;  // the game's code, and the heap's memory under it
u64 mapped_size;

u64 file_hash(const std::string &path, u64 *size) {  // a file's 64-bit FNV-1a, 0 if it can't be read
    FILE *f = fopen(path.c_str(), "rb");
    *size = 0;
    if (!f) return 0;
    static u8 buf[0x10000];
    u64 h = fnv(nullptr, 0);
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0; *size += n) h = fnv(buf, n, h);
    fclose(f);
    return h;
}

double ms_since(u64 t) { return armTicksToNs(armGetSystemTick() - t) / 1e6; }

// the file, open after its header; null with the reason if it isn't one for this NRO
FILE *open_module(const std::string &path, Header &h, std::string &why) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return why = "no " + path, nullptr;
    setvbuf(f, nullptr, _IONBF, 0);  // (straight into the image: no copy)
    alignas(64) static u8 first[0x1000];
    why.clear();
    if (fread(first, 1, sizeof first, f) != sizeof first) why = path + " is cut short";
    memcpy(&h, first, sizeof h);
    if (why.empty() && memcmp(h.magic, "3DSNXMOD", 8)) why = path + " isn't a game's code file";
    if (why.empty() && (h.version != k_version || h.interface_hash != RECOMP_INTERFACE_HASH || (h.translator && h.translator != translator::k_translator)))
        why = path + " was made for another version of 3ds-nx: make it again";
    if (!why.empty()) return fclose(f), nullptr;
    return f;
}

}  // namespace

bool usable(const std::string &dir, std::string &why) {
    Header h;
    FILE *f = open_module(dir + "/code.nxm", h, why);
    if (!f) return false;
    fclose(f);
    const u64 t = armGetSystemTick();
    u64 code_size = 0;
    const u64 code_hash = file_hash(dir + "/code.bin", &code_size);
    if (code_size != h.code_size || code_hash != h.code_hash) return why = dir + "/code.nxm was made from another code.bin: make it again", false;
    LOG("[module] code.bin checked in %.0f ms\n", ms_since(t));
    return true;
}

void unload() {
    if (mapped_to) unmap_image(mapped_to, mapped_from, mapped_size);
    mapped_to = nullptr;
}

bool load(const std::string &dir, std::string &why) {
    const std::string path = dir + "/code.nxm";
    const u64 t0 = armGetSystemTick();
    Header h;
    FILE *f = open_module(path, h, why);
    if (!f) return false;
    const u64 size = h.image_size;
    if (!size || size & 0xFFF || h.text_size & 0xFFF || h.data_at & 0xFFF || h.text_size > h.data_at || h.data_at >= size ||
        h.relr_at + h.relr_size > size || h.table_at + sizeof(Table) > size || h.table_at < h.data_at)
        return fclose(f), why = path + " is damaged", false;
    u8 *from = (u8 *)memalign(0x1000, size);
    if (!from) return fclose(f), why = "no memory for " + path, false;
    const bool whole = fread(from, 1, size, f) == size;
    fclose(f);
    if (!whole) return free(from), why = path + " is cut short", false;
    const double read_ms = ms_since(t0);

    const u64 t2 = armGetSystemTick();
    virtmemLock();
    u8 *to = (u8 *)virtmemFindCodeMemory(size, 0x1000);
#if defined RECOMP_EMULATOR && !defined __SWITCH2__
    // A test build for a Switch emulator on the PC (RECOMP_EMULATOR=1 in build_switch.py's environment): it opens a NRO with no process
    // handle to map code with, and runs what is in any memory. The code runs where it was read. A console refuses that.
    if (envGetOwnProcessHandle() == INVALID_HANDLE) to = from;
#endif
    if (!to) return virtmemUnlock(), free(from), why = "no address for the game's code", false;
    // the addresses, for where it is going to be (DT_RELR: an address, then bitmaps of the 63 words after it)
    u64 fixed = 0, *w = nullptr;
    const u64 *const end = (const u64 *)(from + h.relr_at + h.relr_size);
    for (const u64 *r = (const u64 *)(from + h.relr_at); r < end; r++) {
        u64 e = *r;
        if (!(e & 1)) {
            if (e < h.data_at || e + 8 > size) return virtmemUnlock(), free(from), why = path + " is damaged (its addresses)", false;
            w = (u64 *)(from + e);
            *w++ += (u64)to, fixed++;
        } else {
            for (int k = 0; (e >>= 1); k++)
                if (e & 1) {
                    if ((u8 *)(w + k + 1) > from + size) return virtmemUnlock(), free(from), why = path + " is damaged (its addresses)", false;
                    w[k] += (u64)to, fixed++;
                }
            w += 63;
        }
    }
    Table *const t = (Table *)(from + h.table_at);
    t->imports[0] = (void *)&rt_dispatch, t->imports[1] = (void *)&rt_svc, t->imports[2] = (void *)&rt_preempt;
    t->imports[3] = (void *)&rt_undefined, t->imports[4] = (void *)&rt_jmp_tail;
    if (t->got_mem_at < h.data_at || t->got_mem_at + 8 > size || t->got_flag_at < h.data_at || t->got_flag_at + 8 > size)
        return virtmemUnlock(), free(from), why = path + " is damaged (its table)", false;
    *(void **)(from + t->got_mem_at) = (void *)&g_mem;
    *(void **)(from + t->got_flag_at) = (void *)&rt_preempt_flag;
    armDCacheFlush(from, size);
    const Range ranges[] = {{0, h.text_size, Perm_Rx, 0}, {h.text_size, h.data_at - h.text_size, Perm_R, 0}, {h.data_at, size - h.data_at, Perm_Rw, 0}};
    Range used[3];  // (no empty range)
    u32 n = 0;
    for (const Range &r : ranges)
        if (r.size) used[n++] = r;
    const char *what = "";
    const Result rc = map_image(to, from, size, used, n, &what);
    if (R_SUCCEEDED(rc)) virtmemAddReservation(to, size);
    virtmemUnlock();
    if (R_FAILED(rc)) return free(from), why = hex(what, rc), false;  // (from is the heap's again only when the mapping failed)
    mapped_to = to, mapped_from = from, mapped_size = size;
    armICacheInvalidate(to, h.text_size);
    const double map_ms = ms_since(t2);

    const Table *const m = (const Table *)(to + h.table_at);
    set_game_code((const GuestEntry *)m->entries, *(const u32 *)m->entry_count);
    if (m->cros && m->cro_count)
        set_game_cros((const GuestCro *)m->cros, *(const u32 *)m->cro_count, m->has_static_module && *(const u32 *)m->has_static_module);
    if (m->classes && m->class_count) set_game_classes((const GuestClass *)m->classes, *(const u32 *)m->class_count);
    LOG("[module] %s: %.1f MB at %p, %u entries, %llu addresses fixed; read %.0f ms, mapped %.0f ms\n", path.c_str(),
        size / 1e6, to, *(const u32 *)m->entry_count, (unsigned long long)fixed, read_ms, map_ms);
    return true;
}

}  // namespace game_module
#endif
