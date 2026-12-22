// The console put to sleep is the 3DS's lid closed, and woken, opened (the menu's Controls, "Console's sleep closes it").
// A program is stopped before anything tells it that the console is about to sleep, so the game hears of both when it goes on: the lid
// closed, a second in which it sees that, and the lid opened. Going to the HOME menu stops the program just the same and closes no lid:
// the two are told apart by the system's own record of what the console did (pdm:qry, a change of power among what was written since the last
// look; nothing else changes the console's power while a program is open), or, where that service can't be had, by the clocks: the one that counts seconds goes on in a sleep, and the CPU's counter may not.
#pragma once
#include <switch.h>
#include <algorithm>
#include "services/services.h"

namespace console_sleep {

struct Watch {
    bool record = false;      // pdm:qry answers
    s32 seen = 0;             // the last entry of the record looked at
    s64 clock_s = 0;          // the two clocks, as of the last second
    u64 clock_tick = 0;
    u64 last_tick = 0, next_second = 0;
    int looks = 0;            // how many more looks at the record since it went on (the entry may come a little after)
    u64 look_at = 0, open_at = 0;
    bool resumed = false, ours = false;  // ours: the lid was closed here
    AppletHookCookie cookie;
};
inline Watch &watch() {
    static Watch w;
    return w;
}
inline s64 clock_seconds() {
    TimeSteadyClockTimePoint p;
    return R_SUCCEEDED(timeGetStandardSteadyClockTimePoint(&p)) ? p.time_point : 0;
}
// the entries written since the last look: whether the console slept
inline bool slept() {
    Watch &w = watch();
    s32 total = 0, first = 0, last = 0;
    if (!w.record || R_FAILED(pdmqryGetAvailablePlayEventRange(&total, &first, &last))) return false;
    bool yes = false;
    for (s32 at = std::max(w.seen + 1, last - 63); at <= last;) {
        PdmPlayEvent e[16];
        s32 n = 0;
        if (R_FAILED(pdmqryQueryPlayEvent(at, e, 16, &n)) || n <= 0) break;
        for (s32 i = 0; i < n; i++)
            if (e[i].play_event_type == PdmPlayEventType_PowerStateChange)
                yes = true, LOG("[sleep] the record: power %u\n", e[i].event_data.power_state_change.value);
        at += n;
    }
    w.seen = last;
    return yes;
}

inline void start() {
    Watch &w = watch();
    s32 total = 0, first = 0;
    w.record = R_SUCCEEDED(pdmqryInitialize()) && R_SUCCEEDED(pdmqryGetAvailablePlayEventRange(&total, &first, &w.seen));
    LOG("[sleep] the console's record of its sleeps: %s\n", w.record ? "there" : "not to be had, told by the clocks");
    appletSetRestartMessageEnabled(true);
    appletHook(&w.cookie, [](AppletHookType t, void *) { if (t == AppletHookType_OnResume) watch().resumed = true; }, nullptr);
    w.clock_s = clock_seconds(), w.clock_tick = w.last_tick = armGetSystemTick();
}
inline void stop() {
    appletUnhook(&watch().cookie);
    pdmqryExit();
}

// every VBlank, on the main thread
inline void tick(bool wanted) {
    Watch &w = watch();
    const u64 now = armGetSystemTick(), hz = armGetSystemTickFreq();
    if (w.resumed || now - w.last_tick > hz / 2) {  // stopped for a while: asleep, in the HOME menu or only late
        const s64 gone = clock_seconds() - w.clock_s, counted = (s64)((now - w.clock_tick) / hz);
        const bool by_clock = !w.record && gone > counted + 3;
        if (w.resumed) LOG("[sleep] the program goes on: %lld s by the clock, %lld by the CPU's counter\n", (long long)gone, (long long)counted);
        w.resumed = false, w.looks = by_clock ? 1 : w.record ? 5 : 0, w.look_at = now;
        if (by_clock) w.look_at = 0;  // (known already)
    }
    w.last_tick = now;
    if (w.looks && now >= w.look_at) {
        const bool yes = !w.look_at || slept();
        w.looks = yes ? 0 : w.looks - 1, w.look_at = now + hz / 4;
        if (yes) LOG("[sleep] the console slept%s\n", !wanted ? "" : kernel::lid_closed() ? ": the lid was closed already" : ": the lid closed and opened");
        if (yes && wanted && !kernel::lid_closed()) kernel::lid_set(true), w.ours = true;
        if (yes) w.open_at = now + hz * 6 / 5;
    }
    if (w.open_at && now >= w.open_at) {
        w.open_at = 0;
        slept();  // (the waking's own entry, if it came after the sleep's: not a second sleep)
        if (w.ours) w.ours = false, kernel::lid_set(false);
    }
    if (now >= w.next_second) w.next_second = now + hz, w.clock_s = clock_seconds(), w.clock_tick = now;
}

}  // namespace console_sleep
