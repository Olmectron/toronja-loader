// The games opened in this process. The Homebrew loader puts one program after another in the same process, and on a Switch 2 the eighth
// game opened in one ended in the system's own error (2162-0002, the console to be restarted): on 2026-12-18 with DS games and on
// 2026-12-19 with 3DS ones, both in their first second. What runs out isn't known: the memory, threads and handles written
// below stay the same from one game to the next. So before that many the process is ended on closing the game, at the HOME menu, where
// everything it had is given back.
#pragma once
#include <switch.h>
#include <cstdio>

namespace process_games {

constexpr int k_most = 6;
inline int &opened() {  // this one counted
    static int n = 1;
    return n;
}
// what the process holds: memory, threads, and about how many handles (a new one takes the lowest place free in their table)
inline void say(const char *when) {
    u64 used = 0, total = 0, threads = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const bool have = R_SUCCEEDED(svcGetInfo(&threads, InfoType_FreeThreadCount, CUR_PROCESS_HANDLE, 0));
    // (by a thread made and never started: svcCreateEvent is refused to a program started by HEN, and the kernel ends it for asking)
    Handle h = INVALID_HANDLE;
    u32 place = 0;
    alignas(16) static u8 stack[0x1000];
    if (R_SUCCEEDED(svcCreateThread(&h, (void *)+[](void *) { svcExitThread(); }, nullptr, stack + sizeof stack, 0x3B, -2))) place = h & 0x7FFF, svcCloseHandle(h);
    fprintf(stderr, "[process] %s: game %d of it; %llu of %llu MB; %lld threads free; handles up to %u\n", when, opened(), (unsigned long long)(used >> 20),
            (unsigned long long)(total >> 20), have ? (long long)threads : -1ll, place);
}
inline void start() {
    const char *const path = "sdmc:/3ds-nx/process.txt";
    u64 pid = 0;
    unsigned long long was = 0;
    int n = 0;
    svcGetProcessId(&pid, CUR_PROCESS_HANDLE);
    if (FILE *f = fopen(path, "r")) {
        if (fscanf(f, "%llu %d", &was, &n) != 2 || was != pid || n < 0) n = 0;
        fclose(f);
    }
    opened() = n + 1;
    if (FILE *f = fopen(path, "w")) fprintf(f, "%llu %d\n", (unsigned long long)pid, opened()), fclose(f);
    say("opening");
}
inline bool full() {
#ifdef __SWITCH2__
    return opened() >= k_most;
#else
    return false;
#endif
}

}  // namespace process_games
