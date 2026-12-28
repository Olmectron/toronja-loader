// The size of the picture sent to the display. What is laid out (the screens, the menus, the pointer) is in a 1280x720 picture; the
// window has the display's own pixels: a television's 1080 lines on a Switch and 2160 on a Switch 2, the console's own screen's in
// handheld play. An option holds the television's at another number of lines.
#pragma once
#include <pthread.h>
#include <switch.h>

#include <algorithm>
#include <atomic>

namespace output {
#if defined(__SWITCH2__) || defined(TORONJA_DESKTOP)
constexpr int k_most = 2160;
#else
constexpr int k_most = 1080;
#endif
constexpr int k_lines[] = {0, 720, 1080, 1440, 2160};  // the option's choices; 0: as many as the display has
#if defined(__SWITCH2__) || defined(TORONJA_DESKTOP)
constexpr int k_count = 5;
#else
constexpr int k_count = 3;
#endif
inline bool known(int lines) {
    for (int i = 0; i < k_count; i++)
        if (k_lines[i] == lines) return true;
    return false;
}
inline int step(int lines, int by) {
    int i = 0;
    while (i < k_count - 1 && k_lines[i] != lines) i++;
    return k_lines[(i + by + k_count) % k_count];
}
inline const char *name(int lines) {
    return lines == 720 ? "720p" : lines == 1080 ? "1080p" : lines == 1440 ? "1440p" : lines == 2160 ? "4K" : "Automatic";
}
// The display's own size. The system's answer took 20 to 60 ms at times, and a game lost its pictures by twos and threes, always on the half
// second where the thread that draws asked (Switch 1, 2026-12-28). So a thread of its own asks twice a second, while somebody still wants to
// know, and who draws reads what it last heard.
inline std::atomic<u64> heard{0}, wanted{0};  // w << 32 | h; when it was last read
inline std::atomic<u32> slowest_us{0};        // (for the log) the longest answer since this was last put to 0
inline std::atomic<bool> watching{false};
inline u64 ask() {
    s32 w = 0, h = 0;
    const u64 t = armGetSystemTick();
    const u64 v = R_SUCCEEDED(appletGetDefaultDisplayResolution(&w, &h)) && h > 0 ? (u64)(u32)w << 32 | (u32)h : 720;
    const u32 us = (u32)(armTicksToNs(armGetSystemTick() - t) / 1000);
    if (us > slowest_us) slowest_us = us;
    heard = v;
    return v;
}
inline void *watch(void *) {
    do {
        svcSleepThread(500000000);
        ask();
    } while (armTicksToNs(armGetSystemTick() - wanted) < 5000000000ull);
    watching = false;
    return nullptr;
}
inline void display(s32 *w, s32 *h) {
    wanted = armGetSystemTick();
    u64 v = heard;
#ifdef TORONJA_DESKTOP  // (the window's: no call to a system)
    v = ask();
#else
    if (!watching.exchange(true)) {
        v = ask();
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 32 << 10);
        pthread_t t;
        if (pthread_create(&t, &attr, watch, nullptr) == 0) pthread_detach(t);
        else watching = false;
        pthread_attr_destroy(&attr);
    }
#endif
    *w = (s32)(v >> 32), *h = (s32)(u32)v;
}
inline void size(int asked, int *w, int *h) {
    s32 dw = 0, dh = 0;
    display(&dw, &dh);
    int lines = dh;
    if (asked && appletGetOperationMode() == AppletOperationMode_Console) lines = asked;
#ifdef TORONJA_DESKTOP
    if (!asked && dh >= 720 && dh <= k_most) return void((*w = dw, *h = dh));  // (the window's own, to the pixel)
#endif
    lines = std::clamp(lines, 720, k_most) & ~7;
    *w = lines * 16 / 9, *h = lines;
}
}  // namespace output
