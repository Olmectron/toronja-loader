#ifdef RECOMP_UNIVERSAL
#include "prepare_game.h"

#include <switch.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <vector>

#include "../translator/translate.h"
#include "loader.h"
#include "rt.h"

namespace prepare_game {
namespace {

std::vector<int> cores;  // the ones this program may use

void pin(int k) { svcSetThreadCoreMask(CUR_THREAD_HANDLE, cores[k % cores.size()], 1u << cores[k % cores.size()]); }

bool read_file(const std::string &path, std::vector<u8> &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    out.resize(ftell(f));
    rewind(f);
    const bool ok = fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}

}  // namespace

bool run(const direct::Title &t, std::atomic<int> &progress, std::string &why) {
    const std::string &dir = t.dir;
    std::vector<u8> code, head;
    if (!read_file(dir + "/code.bin", code)) return why = "no " + dir + "/code.bin", false;
    if (!read_file(dir + "/exheader.bin", head) || head.size() < 0x40) return why = "no " + dir + "/exheader.bin", false;
    auto at = [&](int o) {
        u32 v;
        return memcpy(&v, &head[o], 4), v;
    };
    translator::Source src;
    src.code = code.data(), src.code_size = code.size();
    src.text = at(0x10), src.text_pages = at(0x14), src.text_size = at(0x18);
    src.ro = at(0x20), src.ro_size = at(0x28), src.data = at(0x30), src.data_size = at(0x38);
    if (src.text_size > code.size() || src.ro < src.text || src.data < src.ro) return why = dir + "/exheader.bin doesn't go with its code.bin", false;

    src.added = t.added.data(), src.added_count = t.added.size();
    src.switching = t.switching.data(), src.switching_count = t.switching.size();

    // its modules are in its RomFS; an update's RomFS replaces some, and a mod others
    std::string update;
    u64 update_at = 0;
    for (const direct::Part &p : t.parts)
        if (p.name == "update_romfs.bin") update = p.place.file, update_at = p.place.at;
    const direct::File base(t.romfs.file), over(update);
    src.romfs = {t.romfs ? base.f : nullptr, t.romfs.at}, src.update = {over.f, update_at};
    src.modules = t.modules;

    u64 mask = 0;
    svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
    cores.clear();
    for (int k = 0; k < 8; k++)
        if (mask >> k & 1) cores.push_back(k);
    if (cores.empty()) cores.push_back(0);
    translator::Options opt;
    opt.interface_hash = RECOMP_INTERFACE_HASH, opt.threads = cores.size(), opt.on_thread = pin, opt.progress = &progress;
    translator::Report r;
    bool ok = false;
    const u64 began = armGetSystemTick();
    pin(0);
    try {
        ok = translator::translate(src, dir + "/code.nxm", opt, r, why);
    } catch (const std::exception &x) {  // (no memory)
        why = x.what();
    }
    if (!ok) return false;
    LOG("[prepare] %s/code.nxm: %u modules, %u functions (%u left to the interpreter), %llu instructions, %.1f MB, in %.1f s with %d cores: found %.0f ms, "
        "analysed %.0f, written as code %.0f, saved %.0f\n", dir.c_str(), r.modules, r.functions, r.interpreted, (unsigned long long)r.instructions, r.bytes / 1e6,
        armTicksToNs(armGetSystemTick() - began) / 1e9, opt.threads, r.find_ms, r.analyse_ms, r.emit_ms, r.write_ms);
    return true;
}

}  // namespace prepare_game
#endif
