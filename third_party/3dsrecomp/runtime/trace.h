// What each part was at, moment by moment: which thread of the game had the CPU, what the GPU's thread did, the picture's way to the
// screen, files, shaders, waits. Kept in a ring while the log is detailed (log_level 2); when a game of 60 frames a second takes more than one
// VBlank for a frame, the log gets the sums and the order of things of that frame ("[frame]" lines, frontend_switch.cpp).
// A drop with the CPU and the GPU half idle is one part waiting for another, and no average shows which (2026-12-28).
#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "rt.h"

namespace trace {
enum Kind : u8 { GUEST, WAKE, GX, LOCK, PRESENT, SWAP, GPU_WAIT, TEXTURE, SHADER, FILE_READ, IRQ, VBLANK, STEP, KINDS };
// what a STEP was: the presenting's parts, and what a draw of a kind not seen before takes
enum Step : u8 { S_OVERLAY, S_MENU, S_PLAN, S_TRIM, S_SIZE, S_DRAW, S_SEND, S_SHOW, S_FENCES, S_AFTER, S_VERTEX_TEXT, S_FRAGMENT_TEXT, S_PAIR, S_FIRST_BIND, S_STEPS };
struct Span {
    u64 at;
    u32 us, b;
    Kind kind;
    u8 a;
};
constexpr u32 N = 8192;
inline Span ring[N];
inline std::atomic<u32> next{0};
inline std::atomic<bool> on{false};

inline u64 now() {
    return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline void add(Kind kind, u32 a, u32 b, u64 from, u64 to) {
    ring[next.fetch_add(1, std::memory_order_relaxed) % N] = Span{from, (u32)((to - from) / 1000), b, kind, (u8)a};
}
inline void mark(Kind kind, u32 a, u32 b = 0) {
    if (!on.load(std::memory_order_relaxed)) return;
    const u64 t = now();
    add(kind, a, b, t, t);
}
struct Timer {
    Kind kind;
    u32 a, b;
    u64 t0;
    Timer(Kind k, u32 a_ = 0, u32 b_ = 0) : kind(k), a(a_), b(b_), t0(on.load(std::memory_order_relaxed) ? now() : 0) {}
    ~Timer() {
        if (t0) add(kind, a, b, t0, now());
    }
};

inline void (*samples)(u64 from, u64 to);  // prof_switch.cpp: where the game's code was between two times

// from, to: the VBlanks (their times) of the frame before and of this one
inline void report(u64 number, u64 from, u64 to, int vblanks, bool in_full) {
    static const char *const k_gx[] = {"DMA", "list", "fill", "transfer", "copy", "flush", "written", "read"};
    static const char *const k_step[] = {"overlay", "menu", "plan", "trim", "size", "draw", "send", "show", "fences", "after", "vertex-text", "fragment-text", "pair", "first-bind"};
    static const char *const k_left[] = {"", "ready", "sync", "sleep", "arbiter", "", "", ""};
    std::vector<Span> v;
    const u32 end = next.load(), begin = end > N - 64 ? end - (N - 64) : 0;
    for (u32 i = begin; i < end; i++) {
        const Span &s = ring[i % N];
        if (s.at + s.us * 1000ull >= from && s.at <= to) v.push_back(s);
    }
    std::sort(v.begin(), v.end(), [](const Span &x, const Span &y) { return x.at < y.at; });
    u64 sum[KINDS] = {}, thread[256] = {}, gx[8] = {}, guest = 0;
    u32 n[KINDS] = {}, gxn[8] = {}, bytes = 0;
    u64 step[S_STEPS] = {};
    u32 stepn[S_STEPS] = {};
    for (const Span &s : v) {
        sum[s.kind] += s.us, n[s.kind]++;
        if (s.kind == GUEST) thread[s.a] += s.us, guest += s.us;
        if (s.kind == GX) gx[s.a & 7] += s.us, gxn[s.a & 7]++;
        if (s.kind == TEXTURE) bytes += s.b;
        if (s.kind == STEP && s.a < S_STEPS) step[s.a] += s.us, stepn[s.a]++;
    }
    char b[1000];
    int at = snprintf(b, sizeof b, "[frame] %llu: %d VBlanks, %.1f ms. Game:", (unsigned long long)number, vblanks, (double)(to - from) / 1e6);
    const auto more = [&](const char *f, auto... x) { if (at < (int)sizeof b - 90) at += snprintf(b + at, sizeof b - at, f, x...); };
    for (int i = 0; i < 256; i++)
        if (thread[i] >= 100) more(" t%d %.1f", i, thread[i] / 1000.0);
    more(", nobody %.1f, slow wakes %.1f (%u); GPU thread:", std::max(0.0, (double)(to - from) / 1e6 - guest / 1000.0), sum[WAKE] / 1000.0, n[WAKE]);
    for (int i = 0; i < 8; i++)
        if (gx[i] >= 50) more(" %s %.1f (%u)", k_gx[i], gx[i] / 1000.0, gxn[i]);
    more("; of it textures %.1f (%u, %u KB), shaders %.1f (%u), waits for the GPU %.1f (%u); lock %.1f, present %.1f (%u), its swap %.1f; files %.1f (%u)",
         sum[TEXTURE] / 1000.0, n[TEXTURE], bytes >> 10, sum[SHADER] / 1000.0, n[SHADER], sum[GPU_WAIT] / 1000.0, n[GPU_WAIT], sum[LOCK] / 1000.0,
         sum[PRESENT] / 1000.0, n[PRESENT], sum[SWAP] / 1000.0, sum[FILE_READ] / 1000.0, n[FILE_READ]);
    for (int i = 0; i < S_STEPS; i++)
        if (step[i] >= 1000) more("; %s %.1f (%u)", k_step[i], step[i] / 1000.0, stepn[i]);
    LOG("%s\n", b);
    if (!in_full) return;
    if (samples) samples(from, to);
    at = 0;
    for (const Span &s : v) {
        if (s.kind != IRQ && s.kind != VBLANK && s.us < 200) continue;
        const double t = ((double)s.at - (double)from) / 1e6, d = s.us / 1000.0;
        switch (s.kind) {
        case GUEST: more(" %.1f t%u:%.1f-%s", t, s.a, d, k_left[s.b & 7]); break;
        case WAKE: more(" %.1f WAKE t%u:%.1f", t, s.a, d); break;
        case GX: more(" %.1f %s:%.1f", t, k_gx[s.a & 7], d); break;
        case LOCK: more(" %.1f lock:%.1f", t, d); break;
        case PRESENT: more(" %.1f present:%.1f", t, d); break;
        case SWAP: more(" %.1f swap:%.1f", t, d); break;
        case GPU_WAIT: more(" %.1f gpuwait%u:%.1f", t, s.a, d); break;
        case TEXTURE: more(" %.1f tex(%uK):%.1f", t, s.b >> 10, d); break;
        case SHADER: more(" %.1f shader:%.1f", t, d); break;
        case FILE_READ: more(" %.1f file(%uK):%.1f", t, s.b >> 10, d); break;
        case IRQ: more(" %.1f irq%u", t, s.a); break;
        case VBLANK: more(" %.1f VBLANK", t); break;
        case STEP: more(" %.1f %s:%.1f", t, k_step[s.a < S_STEPS ? s.a : 0], d); break;
        default: break;
        }
        if (at > (int)sizeof b - 120) LOG("[frame]  %s\n", b), at = 0;
    }
    if (at) LOG("[frame]  %s\n", b);
}
}  // namespace trace
