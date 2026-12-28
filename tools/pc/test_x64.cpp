// The x86-64 translator against the interpreter (which does what the recompiler's own definitions say): random instructions, alone and
// in short runs with branches, ARM and Thumb, from random registers. Every register, flag, float and byte of a stretch of memory
// must come out the same.
//   test_x64 [seed] [functions]
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "../../port/switch/game_module.h"
#include "../../port/translator/program.h"
#include "cpu.h"
#include "rt.h"

using namespace translator;
extern "C" int rt_interp_step(CPU *c, u32 pc, u32 *next, u32 *aux);

// ---- what the runtime is, here
u8 *g_mem;
u64 g_frame;
extern "C" {
volatile u32 rt_preempt_flag;
}
static const GuestEntry *entries;
static u32 entry_count, undefineds;
void set_game_code(const GuestEntry *e, u32 n) { entries = e, entry_count = n; }
void set_game_cros(const GuestCro *, u32, bool) {}
void set_game_classes(const GuestClass *, u32) {}
void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt), vprintf(fmt, ap), va_end(ap);
}
extern "C" {
void rt_dispatch(CPU *, u32) { printf("rt_dispatch called\n"), exit(1); }
void rt_svc(CPU *, u32) {}
void rt_preempt(CPU *) {}
void rt_undefined(CPU *, u32, u32) { undefineds++; }
void rt_jmp_tail(CPU *, GuestFn) {}
}
// what is touched outside the stretch compared gets a page of zeros, taken away again after each run
static std::vector<u8 *> touched;
static void untouch() {
    for (u8 *p : touched) VirtualFree(p, 0x1000, MEM_DECOMMIT);
    touched.clear();
}
static LONG CALLBACK touch(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    u8 *const at = (u8 *)e->ExceptionRecord->ExceptionInformation[1];
    if (at < g_mem - 0x10000 || at >= g_mem + (1ull << 32) + 0x10000) return EXCEPTION_CONTINUE_SEARCH;
    touched.push_back((u8 *)((uintptr_t)at & ~0xFFFull));
    return VirtualAlloc(at, 1, MEM_COMMIT, PAGE_READWRITE) ? EXCEPTION_CONTINUE_EXECUTION : EXCEPTION_CONTINUE_SEARCH;
}

static std::mt19937 rng;
static u32 rnd() { return rng(); }
static u32 rnd(u32 n) { return rng() % n; }
constexpr u32 TEXT = 0x2A510000, AREA = 0x08000000, AREA_SIZE = 0x8000, LR = 0x00FFFFF0;

static u32 value(bool pointers) {
    static constexpr u32 edges[] = {0, 1, 2, 31, 32, 33, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFE, 0xFFFFFFFF, 0x80008000, 0x7FFF7FFF};
    const u32 k = rnd(8);
    if (pointers ? k < 7 : k < 1) return AREA + 0x2000 + rnd(0x2000);
    return k < 3 ? edges[rnd(sizeof edges / 4)] : k < 5 ? rnd(300) : rnd();
}
static float real() {
    static constexpr float edges[] = {0.f, -0.f, 1.f, -1.f, 0.5f, -0.5f, 2147483648.f, -2147483648.f, 4294967296.f, 1e30f, -1e30f, INFINITY, -INFINITY, NAN, 1.5f, 2.5f};
    const u32 k = rnd(8);
    return k < 2 ? edges[rnd(16)] : k < 6 ? (int)(rnd() % 200000 - 100000) / 64.f : U2F(rnd());
}

static u32 random_arm(bool alone) {
    const u32 cond = rnd(4) ? 14 : rnd(14);
    for (;;) {
        u32 w = (rnd() & 0x0FFFFFFF) | cond << 28;
        const u32 t = w >> 25 & 7;
        if (t == 5 || (w >> 24 & 15) == 15) continue;
        if (t >= 6) {
            w = (w & ~0xF00u) | (rnd(2) ? 0xA00 : 0xB00);
            if (t == 7 && rnd(3) == 0) w = (w & ~0x00F00000u) | 0xB << 20, w |= 0x40;  // (the conversions and compares)
            if (t == 6) w &= rnd(4) ? ~0xE0u : ~0u;
            if ((w & 0x0FFF0FF0) == 0x0EE10A10 && !alone) continue;  // vmsr
        }
        if (t == 0 && rnd(3) == 0) w |= 0x90;                             // multiplications, halves
        if (t == 0 && rnd(4) == 0) w = (w & ~0x01900000u) | 0x01000000;   // the odd ones
        if (t == 3 && rnd(2)) w |= 0x10, w = rnd(2) ? w | 0xF000 : w;     // media
        if (t == 0 && (w & 0x0F900090) == 0x01000010 && rnd(2)) w |= 0xF0000;
        return w;
    }
}

struct Test {
    u32 key, words, first;
};

int main(int argc, char **argv) {
    const u32 seed = argc > 1 ? atoi(argv[1]) : 1, count = argc > 2 ? atoi(argv[2]) : 20000;
    rng.seed(seed);
    AddVectoredExceptionHandler(1, touch);
    g_mem = (u8 *)VirtualAlloc(nullptr, (1ull << 32) + 0x20000, MEM_RESERVE, PAGE_READWRITE) + 0x10000;
    VirtualAlloc(g_mem + AREA, AREA_SIZE, MEM_COMMIT, PAGE_READWRITE);

    // the program: calls to every function, then the functions
    Image none;
    std::vector<u32> code(count + 1);
    std::vector<Test> tests;
    CPU scratch = {};
    for (u32 k = 0; k < count; k++) {
        const bool th = k % 4 == 3, alone = k & 4;
        const u32 at = TEXT + 4 * code.size(), n = alone ? 1 : 2 + rnd(8);
        code[k] = th ? 0xFA000000 | ((at - (TEXT + 4 * k) - 8) >> 2 & 0xFFFFFF) : 0xEB000000 | ((at - (TEXT + 4 * k) - 8) >> 2 & 0xFFFFFF);
        const u32 first = code.size();
        if (!th) {
            for (u32 j = 0; j < n; j++) {
                if (j + 1 < n && !alone && rnd(4) == 0) {  // a branch over some of the rest
                    code.push_back(rnd(15) << 28 | 0x0A000000 | rnd(n - j - 1));
                    continue;
                }
                for (;;) {
                    const u32 w = random_arm(alone);
                    Ins i;
                    decode_arm(i, TEXT + 4 * code.size(), w, none);
                    if (i.kind != OP || i.wr & 0xF000 || (w >> 12 & 15) == 15 || (w >> 16 & 15) == 15) continue;
                    if ((w & 0x0E000000) == 0x08000000 && (w & 0x8000 || !(w & 0xFFFF) || w >> 22 & 1)) continue;
                    const bool lng = (w & 0x0E8000F0) == 0x00800090 || (w & 0x0FF000F0) == 0x00400090 || (w & 0x0FF00090) == 0x01400080 ||
                                     (w & 0x0FF00010) == 0x07400010 || ((w & 0x0FF00000) == 0x0C500000 && w >> 8 & 8);
                    if (lng && (w >> 12 & 15) == (w >> 16 & 15)) continue;  // (both halves in one register: not defined)
                    const u32 a = TEXT;
                    VirtualAlloc(g_mem + a, 4, MEM_COMMIT, PAGE_READWRITE), memcpy(g_mem + a, &w, 4);
                    for (u32 &r : scratch.r) r = AREA + 0x3000;
                    u32 next, aux;
                    memset(&scratch.nf, 0, 24), scratch.fpscr = 0;
                    u32 run = w | 0xE0000000;
                    run &= 0xEFFFFFFF, memcpy(g_mem + a, &run, 4);
                    if (rt_interp_step(&scratch, a, &next, &aux)) continue;
                    code.push_back(w);
                    break;
                }
            }
            code.push_back(0xE10FC000);  // mrs r12, cpsr
            code.push_back(0xE12FFF1E);  // bx lr
        } else {
            std::vector<u16> t;
            for (u32 j = 0; j < n; j++) {
                if (j + 1 < n && !alone && rnd(4) == 0) {
                    t.push_back(0xD000 | rnd(14) << 8 | rnd(n - j - 1));
                    if ((t.back() & 0xFF) == 0) t.back() |= 0;  // (over one instruction)
                    continue;
                }
                for (;;) {
                    const u32 w = rnd(0xD000);
                    Ins i;
                    decode_thumb(i, at + 2 * t.size(), w, 0, none);
                    if (i.kind != OP || i.wr & 0xF000 || (w >> 12 == 11 && (w >> 8 & 15) != 2 && (w >> 8 & 15) != 10) || (w >> 11 == 9)) continue;
                    if (w >> 12 == 12 && !(w & 0xFF)) continue;
                    if ((w >> 8 & 15) == 10 && w >> 12 == 11 && (w >> 6 & 3) == 2) continue;
                    t.push_back(w);
                    break;
                }
            }
            // sp shows the flags: bpl, bne, bcc, bvc over an addition each
            for (u32 j = 0; j < 4; j++) t.push_back(std::vector<u16>{0xD500, 0xD100, 0xD300, 0xD700}[j] | 0), t.push_back(0xB000 | 1 << j);
            t.push_back(0x4770);
            if (t.size() & 1) t.push_back(0x46C0);
            for (size_t j = 0; j < t.size(); j += 2) code.push_back(t[j] | t[j + 1] << 16);
        }
        tests.push_back({at | th, n, first});
    }
    code[count] = 0xE12FFF1E;
    const u32 size = 4 * code.size(), pages = (size + 0xFFF) / 0x1000;
    code.resize(pages * 0x400);
    VirtualAlloc(g_mem + TEXT, 4 * code.size(), MEM_COMMIT, PAGE_READWRITE);
    memcpy(g_mem + TEXT, code.data(), 4 * code.size());

    Source src;
    src.code = (const u8 *)code.data(), src.code_size = 4 * code.size(), src.text = TEXT, src.text_size = size, src.text_pages = pages;
    src.ro = src.data = TEXT + 0x1000 * pages;
    Options opt;
    opt.threads = 4, opt.interface_hash = RECOMP_INTERFACE_HASH;
    Report rep;
    std::string why;
    if (!translate(src, "./code.nxm", opt, rep, why) || !game_module::load(".", why)) return printf("%s\n", why.c_str()), 1;
    printf("%u functions (%u left to the interpreter), %llu instructions, %.1f MB\n", rep.functions, rep.interpreted, (unsigned long long)rep.instructions, rep.bytes / 1e6);

    static u8 before[AREA_SIZE], after[AREA_SIZE];
    u32 bad = 0, ran = 0, missing = 0;
    for (const Test &t : tests) {
        u32 lo = 0, hi = entry_count;
        while (lo < hi) {
            const u32 mid = (lo + hi) / 2;
            entries[mid].addr < t.key ? lo = mid + 1 : hi = mid;
        }
        if (lo == entry_count || entries[lo].addr != t.key) {
            missing++, printf("no function %08x: %08x\n", t.key, code[t.first]);
            continue;
        }
        for (u32 round = 0; round < 12; round++) {
            CPU a = {};
            for (u32 n = 0; n < 13; n++) a.r[n] = value(round & 1);
            a.r[13] = AREA + 0x2000 + 4 * rnd(0x400), a.r[14] = LR;
            for (u32 *f : {&a.nf, &a.zf, &a.cf, &a.vf, &a.qf}) *f = rnd(2);
            a.ge = rnd(16), a.fpscr = rnd(4) << 22 | rnd(16) << 28, a.tls = rnd();
            for (float &f : a.s) f = real();
            CPU b = a;
            const CPU was = a;
            for (u8 &x : before) x = rnd();
            memcpy(g_mem + AREA, before, AREA_SIZE);
            entries[lo].fn(&a, 0);
            untouch();
            memcpy(after, g_mem + AREA, AREA_SIZE), memcpy(g_mem + AREA, before, AREA_SIZE);
            if (memcmp(g_mem + TEXT, code.data(), 4 * code.size())) memcpy(g_mem + TEXT, code.data(), 4 * code.size());  // (a store went there)
            u32 pc = t.key, next, aux;
            bool wraps = false;  // (an address at the ends of memory, where the code doesn't wrap as the 3DS would)
            for (int steps = 0; steps < 100; steps++) {
                for (u32 r : b.r) wraps |= r > 0xFFFFF000 || r < 0x1000;
                rt_interp_step(&b, pc, &next, &aux), pc = next;
                if (pc == LR) break;
            }
            untouch();
            b.pc = pc, ran++;
            bool same = !memcmp(a.r, b.r, 60) && a.pc == b.pc && a.qf == b.qf && a.ge == b.ge && a.fpscr == b.fpscr && !memcmp(after, g_mem + AREA, AREA_SIZE);
            for (u32 n = 0; n < 32; n++) same &= F2U(a.s[n]) == F2U(b.s[n]) || (a.s[n] != a.s[n] && b.s[n] != b.s[n]);
            if (same) continue;
            // (a double's halves: not numbers of their own)
            bool nan = true;
            for (u32 n = 0; n < 32; n++)
                if (F2U(a.s[n]) != F2U(b.s[n])) nan &= std::isnan(D2F(a.s[n & ~1], a.s[n | 1])) && std::isnan(D2F(b.s[n & ~1], b.s[n | 1]));
            if (nan && !memcmp(a.r, b.r, 60) && a.pc == b.pc && a.qf == b.qf && a.ge == b.ge && a.fpscr == b.fpscr) continue;
            if (wraps) continue;
            if (++bad > 12) break;
            printf("--- %08x (%u instructions):", t.key, t.words);
            for (u32 j = 0; j < (t.key & 1 ? t.words / 2 + 1 : t.words); j++) printf(" %08x", code[t.first + j]);
            printf("\n    from");
            for (u32 r : was.r) printf(" %08x", r);
            printf(" nzcv %u%u%u%u\n", was.nf, was.zf, was.cf, was.vf);
            for (u32 n = 0; n < 15; n++)
                if (a.r[n] != b.r[n]) printf("    r%u is %08x, should be %08x\n", n, a.r[n], b.r[n]);
            for (u32 n = 0; n < 32; n++)
                if (F2U(a.s[n]) != F2U(b.s[n])) printf("    s%u is %08x, should be %08x\n", n, F2U(a.s[n]), F2U(b.s[n]));
            if (a.qf != b.qf || a.ge != b.ge || a.fpscr != b.fpscr || a.pc != b.pc)
                printf("    q %u/%u ge %x/%x fpscr %08x/%08x pc %08x/%08x\n", a.qf, b.qf, a.ge, b.ge, a.fpscr, b.fpscr, a.pc, b.pc);
            for (u32 n = 0; n < AREA_SIZE; n++)
                if (after[n] != g_mem[AREA + n]) {
                    printf("    memory differs from %08x on\n", AREA + n);
                    break;
                }
            break;
        }
        if (bad > 12) break;
    }
    printf("%u runs, %u wrong, %u functions not found\n", ran, bad, missing);
    return bad || missing;
}
