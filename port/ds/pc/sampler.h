// A sampling profiler for the PC runner on Windows (DS_SAMPLE): another thread stops the main one every 100 microseconds and notes
// where it was. sampler_report() writes the addresses and counts to a file, for addr2line.
#pragma once
#ifdef DS_SAMPLE
#include <windows.h>

#include <map>
#include <stdio.h>

namespace sampler {
inline HANDLE target;
inline volatile bool running = true;
// (a fixed buffer: nothing is allocated while the main thread is stopped, which may hold the heap's lock)
inline DWORD64 rips[1 << 20];
inline volatile unsigned n_rips;

inline DWORD WINAPI run(LPVOID) {
    while (running) {
        Sleep(0);
        LARGE_INTEGER f, t0, t;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        do QueryPerformanceCounter(&t); while ((t.QuadPart - t0.QuadPart) * 10000 < f.QuadPart);
        if (SuspendThread(target) == (DWORD)-1) continue;
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(target, &ctx) && n_rips < (1u << 20)) rips[n_rips++] = ctx.Rip;
        ResumeThread(target);
    }
    return 0;
}

inline void start() {
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &target, 0, FALSE, DUPLICATE_SAME_ACCESS);
    CreateThread(nullptr, 0, run, nullptr, 0, nullptr);
}

inline void report(const char *path) {
    running = false;
    Sleep(5);
    FILE *f = fopen(path, "w");
    if (!f) return;
    const DWORD64 base = (DWORD64)GetModuleHandleA(nullptr);
    std::map<DWORD64, unsigned> hits;
    for (unsigned i = 0; i < n_rips; i++) hits[rips[i]]++;
    for (auto &kv : hits) fprintf(f, "%llx %u\n", (unsigned long long)(kv.first - base), kv.second);
    fclose(f);
}
}  // namespace sampler
#endif
