// The translator on the PC, for tools/switch/test_translator.py and the differential test (tools/recomp/difftest):
//   translate <code.bin> <the seven numbers of Source> <out.nxm> <interface hash> [threads] [lo-hi ...] [romfs=<file>] [update=<file>]
//   translate <code.bin> <the seven numbers of Source> <folder> asm [threads] [lo-hi ...]...  the functions as assembly, one by one
// lo-hi: ranges of safe code, in hex; +lo-hi: of code a mod put in the data
#if defined(TRANSLATOR_PC) && !defined(TRANSLATOR_X64)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "emit.h"
#include "translate.h"

using namespace translator;

static std::string name(u32 key) {
    char b[16];
    return snprintf(b, sizeof b, "%c_%08x", key & 1 ? 't' : 'f', key & ~1u), b;
}

// as a64.py writes them: the instructions as words, what they refer to by name
static int as_assembly(const Source &src, const std::string &folder) {
    Program p;
    std::string why;
    if (!p.find(src, why)) return fprintf(stderr, "%s\n", why.c_str()), 1;
    p.solve();
    FILE *marks = fopen((folder + "/a64_marks.txt").c_str(), "wb"), *f = nullptr;
    if (!marks) return fprintf(stderr, "can't write in %s\n", folder.c_str()), 1;
    for (const Range &r : p.safe) printf("safe range %x-%x\n", r.lo, r.hi);
    Walk w;
    u32 left = 0;
    for (u32 k = 0; k < p.keys.size(); k++) {
        if (p.flag_returning[k]) fprintf(marks, "fr %x\n", p.keys[k]);
        if (p.flag_reading[k]) fprintf(marks, "fre %x\n", p.keys[k]);
        if (k % 400 == 0) {
            if (f) fclose(f);
            char b[32];
            snprintf(b, sizeof b, "/code_%03u.s", k / 400);
            if (!(f = fopen((folder + b).c_str(), "wb"))) return 1;
            fprintf(f, "\t.text\n");
        }
        Code c;
        emit_function(p, k, w, c);
        if (!c.interpreted.empty()) {
            left++;
            continue;
        }
        const std::string n = name(p.keys[k]);
        fprintf(f, "\t.p2align 4\n\t.global %s\n\t.type %s, %%function\n%s:\n", n.c_str(), n.c_str(), n.c_str());
        static const char *const imports[] = {"rt_dispatch", "rt_svc", "rt_preempt", "rt_undefined", "rt_jmp_tail"};
        auto r = c.refs.begin();  // (the stubs' come after the body's)
        for (u32 j = 0; j < c.text.size(); j++) {
            if (r == c.refs.end() || r->at != j) {
                fprintf(f, "\t.inst 0x%08x\n", c.text[j]);
                continue;
            }
            const std::string to = r->kind == Ref::RUNTIME ? imports[r->to] : r->to == G_MEM ? "g_mem" : r->to == PREEMPT_FLAG ? "rt_preempt_flag" : name(r->to);
            const u32 x = c.text[j], d = x & 31;
            if (r->kind == Ref::GOT_PAGE) fprintf(f, "\tadrp x%u, :got:%s\n", d, to.c_str());
            else if (r->kind == Ref::GOT_LOW) fprintf(f, "\tldr x%u, [x%u, :got_lo12:%s]\n", d, x >> 5 & 31, to.c_str());
            else fprintf(f, "\t%s %s\n", x >> 31 ? "bl" : "b", to.c_str());
            r++;
        }
        if (r != c.refs.end()) return fprintf(stderr, "%s: refs out of order\n", n.c_str()), 1;
        fprintf(f, "\t.size %s, .-%s\n\n", n.c_str(), n.c_str());
    }
    if (f) fclose(f);
    fclose(marks);
    return printf("%zu functions (%u left to the interpreter)\n", p.keys.size(), left), 0;
}

int main(int argc, char **argv) {
    if (argc < 11) return fprintf(stderr, "translate <code.bin> <text> <size> <pages> <rodata> <size> <data> <size> <out.nxm> <interface hash> [threads] [lo-hi ...]\n"), 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f) return fprintf(stderr, "no %s\n", argv[1]), 1;
    std::vector<uint8_t> code;
    static uint8_t buf[1 << 16];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f));) code.insert(code.end(), buf, buf + n);
    fclose(f);
    auto num = [&](int k) { return (uint32_t)strtoul(argv[k], nullptr, 0); };
    Source src = {code.data(), (uint32_t)code.size(), num(2), num(3), num(4), num(5), num(6), num(7), num(8)};
    std::vector<Range> safe, added;
    std::vector<Source::Switch> switching;
    for (int k = 12; k < argc; k++) {
        char *end;
        if (!strncmp(argv[k], "romfs=", 6) || !strncmp(argv[k], "update=", 7)) {
            FILE *&to = argv[k][0] == 'r' ? src.romfs.file : src.update.file;
            if (!(to = fopen(strchr(argv[k], '=') + 1, "rb"))) return fprintf(stderr, "no %s\n", argv[k]), 1;
            continue;
        }
        if (argv[k][0] == '~') {  // ~<address>:<the other word>: a word switched while the game runs
            const u32 a = strtoul(argv[k] + 1, &end, 16);
            switching.push_back({a, (u32)strtoul(end + 1, nullptr, 16)});
            continue;
        }
        const bool mod = argv[k][0] == '+';
        const u32 lo = strtoul(argv[k] + mod, &end, 16);
        (mod ? added : safe).push_back({lo, (u32)strtoul(end + 1, nullptr, 16)});
    }
    src.safe = safe.data(), src.safe_count = safe.size(), src.added = added.data(), src.added_count = added.size();
    src.switching = switching.data(), src.switching_count = switching.size();
    if (!strcmp(argv[10], "asm")) return as_assembly(src, argv[9]);
    Options opt;
    opt.interface_hash = num(10), opt.threads = argc > 11 ? atoi(argv[11]) : 1;
    Report r;
    std::string why;
    if (!translate(src, argv[9], opt, r, why)) return fprintf(stderr, "%s\n", why.c_str()), 1;
    printf("%u modules, %u functions (%u left to the interpreter), %llu instructions, %.1f MB; found in %.0f ms, analysed in %.0f, written as code in %.0f, saved in %.0f\n",
           r.modules, r.functions, r.interpreted, (unsigned long long)r.instructions, r.bytes / 1e6, r.find_ms, r.analyse_ms, r.emit_ms, r.write_ms);
}
#endif
