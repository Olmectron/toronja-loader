// A program for the PC (tools/switch/dk_shaders.py prepare builds and runs it): the deko3d build's vertex shaders for a game's vertex
// programs, before any run draws with them. Each is written as v_<fnv64 of the text>.glsl, the name port/switch/dkgl.cpp looks a compiled
// shader up by; the text comes from the code the console runs (shadergen.cpp's gen_vs_glsl, port/switch/dk_vertex_text.h), so the hashes
// are the console's.
//
//   vertex_shaders <out folder> [--texts <folder>] [--card <folder>] <log>...
//       logs of "VS  " records (tools/dvlb_to_log.py's dvlb.bin: every program in the game's files). --texts: each one's text as the
//       card keeps it. --card: a card's folder for the game (3ds-nx/cache/<title id>): the vertex programs its runs drew with, kept
//       there as vs_<key>.glsl, shaped as the console shapes them at its start (gl_backend.cpp's gl_start), so the ones the game's
//       files didn't show are compiled here too. Without it the console compiled each again after every change of the texts' form:
//       65 of one game's at a start of 188 s, and where its compiler check failed they were left to the CPU (console, 2026-12-05).
//
// For each record, every set of the bools its flow control reads (up to shadergen.h's kVsBoolsMade of them), as shadergen_main.cpp
// does. A draw whose output map or integer uniforms differ from the record's makes another text: the console compiles that one itself.
// Also writes <out folder>/vertex_keys.txt: "<vs_variant_key> <text hash>" for each, to check against a run's dkmap.txt.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gpu/pica.h"
#include "dk_vertex_text.h"
#include "shadergen.h"

using namespace gpu;

namespace {
struct VsRecord {
    u32 entry;
    std::vector<u32> code, swz;
    u8 b[16], iu[16];
    s8 slots[24];
};
std::vector<VsRecord> records;

std::vector<u8> read_file(const char *path) {
    std::vector<u8> d;
    FILE *f = fopen(path, "rb");
    if (!f) return d;
    fseek(f, 0, SEEK_END);
    d.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    if (fread(d.data(), 1, d.size(), f) != d.size()) d.clear();
    fclose(f);
    return d;
}

// the "VS  " records of a log (shadergen_main.cpp's read_log); the rest of a log ends the reading
void read_log(const char *path) {
    const std::vector<u8> d = read_file(path);
    size_t p = 0;
    auto at = [&](size_t o) { u32 v; memcpy(&v, &d[o], 4); return v; };
    while (p + 16 <= d.size() && !memcmp(&d[p], "VS  ", 4)) {
        VsRecord r;
        r.entry = at(p + 4);
        const u32 nc = at(p + 8), ns = at(p + 12);
        if (nc > 4096 || ns > 4096 || p + 16 + (size_t)(nc + ns) * 4 + 56 > d.size()) break;
        p += 16;
        r.code.assign((const u32 *)&d[p], (const u32 *)&d[p] + nc);
        r.swz.assign((const u32 *)&d[p + nc * 4], (const u32 *)&d[p + nc * 4] + ns);
        p += (size_t)(nc + ns) * 4;
        memcpy(r.b, &d[p], 16);
        memcpy(r.iu, &d[p + 16], 16);
        memcpy(r.slots, &d[p + 32], 24);
        p += 56;
        records.push_back(std::move(r));
    }
}

unsigned long long fnv64(const std::string &s) {
    unsigned long long h = 0xcbf29ce484222325ull;
    for (unsigned char c : s) h = (h ^ c) * 0x100000001b3ull;
    return h;
}
}  // namespace

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: vertex_shaders <out folder> <log>...\n");
        return 2;
    }
    const std::string out = argv[1];
    std::string raw_dir, card_dir;
    for (int a = 2; a < argc; a++) {
        if (!strcmp(argv[a], "--texts") && a + 1 < argc) raw_dir = argv[++a];
        else if (!strcmp(argv[a], "--card") && a + 1 < argc) card_dir = argv[++a];
        else if (!strcmp(argv[a], "--exact-alt")) dk_precise = 2;  // (precise_position = 2: exact, another way)
        else if (!strcmp(argv[a], "--imprecise")) dk_precise = 0;  // (the game's render.txt: precise_position = 0, as the console reads it)
        else read_log(argv[a]);
    }
    std::set<unsigned long long> written;
    std::map<unsigned long long, unsigned long long> keys;
    u32 texts = 0, failed = 0, cpu = 0;
    for (const VsRecord &r : records) {
        std::vector<u32> code = r.code, swz = r.swz;
        const u32 nc = (u32)code.size();
        code.resize(4096);
        swz.resize(4096);
        ShaderProgram *p = shader_decode(code.data(), nc, swz.data());
        u64 identity;
        u32 mask, loops;
        shader_entry_info(p, r.entry, &identity, &mask, &loops);
        std::vector<u32> bits;
        for (u32 i = 0; i < 16; i++)
            if ((mask >> i) & 1) bits.push_back(i);
        const u32 combos = bits.size() <= kVsBoolsMade ? 1u << bits.size() : 1;
        u32 own = 0;
        for (u32 i = 0; i < 16; i++)
            if (r.b[i]) own |= 1u << i;
        for (u32 c = 0; c < combos; c++) {
            bool b[16];
            memcpy(b, r.b, 16);
            if (combos > 1)
                for (size_t k = 0; k < bits.size(); k++) b[bits[k]] = (c >> k) & 1;
            u32 bm = 0;
            for (u32 i = 0; i < 16; i++)
                if (b[i]) bm |= 1u << i;
            if (bm != own && !shader_ends(p, r.entry, bm)) continue;  // (a set under which it never ends: no game draws with it)
            u32 inputs = 0;
            std::string gen = gen_vs_glsl(p, r.entry, bm, (const u8 (*)[4])r.iu, r.slots, &inputs);
            shader_left_glsl(p, r.entry, gen);  // (as the console does: gl_backend.cpp, vp_shader)
            if (gen.empty()) {
                failed++;
                continue;
            }
            std::vector<uint8_t> ints;
            std::string gl_text;
            std::string text = dk_vertex_text(gen, ints, &gl_text);
            const u64 vkey = vs_variant_key(p, r.entry, b, r.slots) ^ shader_left_tag(p, r.entry);  // (as the console: gl_backend.cpp)
            if (!raw_dir.empty() && !gl_text.empty()) {  // (to check against the card's vs_<key>.glsl, the console's own)
                char rp[600];
                snprintf(rp, sizeof rp, "%s/vs_%016llx.glsl", raw_dir.c_str(), (unsigned long long)vkey);
                if (FILE *f = fopen(rp, "wb")) fwrite(gl_text.data(), 1, gl_text.size(), f), fclose(f);
            }
            if (text.empty()) {
                cpu++;
                continue;
            }
            if (text.compare(0, 12, "#version 430") == 0) text[10] = '5';  // (as dkgl.cpp names it: 430 and 450 are one shader)
            const unsigned long long h = fnv64(text);
            keys[vkey] = h;
            if (!written.insert(h).second) continue;
            char path[600];
            snprintf(path, sizeof path, "%s/v_%016llx.glsl", out.c_str(), h);
            FILE *f = fopen(path, "wb");
            if (!f) {
                fprintf(stderr, "can't write %s\n", path);
                return 1;
            }
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
            texts++;
        }
    }
    u32 card_texts = 0, card_new = 0;
    if (!card_dir.empty()) {
        std::error_code ec;
        for (const auto &e : std::filesystem::directory_iterator(card_dir, ec)) {
            const std::string name = e.path().filename().string();
            if (name.size() != 24 || name.compare(0, 3, "vs_") != 0 || name.compare(19, 5, ".glsl") != 0) continue;
            const unsigned long long vkey = strtoull(name.substr(3, 16).c_str(), nullptr, 16);
            const std::vector<u8> d = read_file(e.path().string().c_str());
            std::string src(d.begin(), d.end());
            // (as gl_start: a text kept already shaped is not shaped again)
            if (src.empty() || src.find("{ bool fl") != std::string::npos || src.find("bool far") != std::string::npos ||
                src.find("vs_negi") != std::string::npos)
                continue;
            std::vector<uint8_t> ints;
            std::string text = dk_vertex_glsl(src, ints, nullptr, 0, vkey);
            if (text.empty()) continue;
            text = shader_text::separable_vs(text);
            if (text.compare(0, 12, "#version 430") == 0) text[10] = '5';
            const unsigned long long h = fnv64(text);
            card_texts++;
            keys[vkey] = h;
            if (!written.insert(h).second) continue;
            char path[600];
            snprintf(path, sizeof path, "%s/v_%016llx.glsl", out.c_str(), h);
            FILE *f = fopen(path, "wb");
            if (!f) {
                fprintf(stderr, "can't write %s\n", path);
                return 1;
            }
            fwrite(text.data(), 1, text.size(), f);
            fclose(f);
            card_new++;
        }
    }
    FILE *k = fopen((out + "/vertex_keys.txt").c_str(), "w");
    if (k) {
        for (const auto &[key, h] : keys) fprintf(k, "%016llx %016llx\n", (unsigned long long)key, h);
        fclose(k);
    }
    printf("%zu vertex programs: %u shaders written, %u sets not translated, %u left to the CPU (a loop); the card's runs: %u, %u of them not among those\n",
           records.size(), texts, failed, cpu, card_texts, card_new);
    return 0;
}
