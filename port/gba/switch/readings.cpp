#include "readings.h"
#include "../../switch/heap_given.h"

#include <algorithm>
#include <utility>

extern "C" char *fake_heap_start, *fake_heap_end;  // (libnx: the heap malloc is given)

namespace gbxread {
namespace {
Readings r;
bool open, clocks, session_ok[3], gpu_ok;
ClkrstSession session[3];
u32 gpu;
u64 tick[3], idle[3];

void begin() {
    static const PcvModuleId of[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
    open = true, r = {};
    std::fill_n(tick, 3, 0);
    clocks = R_SUCCEEDED(clkrstInitialize());
    for (int i = 0; i < 3; i++) session_ok[i] = clocks && R_SUCCEEDED(clkrstOpenSession(&session[i], of[i], 3));
#ifndef __SWITCH2__  // (that console's driver isn't reached this way)
    if (R_SUCCEEDED(nvInitialize())) {
        gpu_ok = R_SUCCEEDED(nvOpen(&gpu, "/dev/nvhost-ctrl-gpu"));
        if (!gpu_ok) nvExit();
    }
#endif
}
// a core tells its idle time only to who runs on it: this thread goes round the three
int busiest() {
    s32 core = 0;
    u64 mask = 0;
    if (R_FAILED(svcGetThreadCoreMask(&core, &mask, CUR_THREAD_HANDLE))) return -1;
    int most = -1;
    for (int c = 0; c < 3; c++) {
        u64 i = 0;
        if (R_FAILED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, c, BIT(c))) || R_FAILED(svcGetInfo(&i, InfoType_IdleTickCount, INVALID_HANDLE, (u64)-1))) continue;
        const u64 t = armGetSystemTick(), dt = t - tick[c], di = i - idle[c];
        if (tick[c] && dt) most = std::max(most, di >= dt ? 0 : (int)((dt - di) * 100 / dt));
        tick[c] = t, idle[c] = i;
    }
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, (u32)mask);
    return most;
}
}  // namespace

const Readings &read() {
    if (!open) begin();
    for (int i = 0; i < 3; i++) {
        u32 hz = 0;
        if (session_ok[i]) clkrstGetClockRate(&session[i], &hz);
        r.mhz[i] = hz / 1000000;
    }
    r.load[0] = busiest();
#ifndef __SWITCH2__
    u32 tenths = 0;
    r.load[1] = gpu_ok && R_SUCCEEDED(nvIoctl(gpu, 0x80044715, &tenths)) ? (int)std::min<u32>(100, tenths / 10) : -1;
#endif
    // (the system's count has the whole heap in it: so that less the heap, and the part of it malloc has handed out. All of it: malloc
    // has no such heap there, and the figure would say nothing)
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    const u64 heap = (u64)(fake_heap_end - fake_heap_start), arena = heap_given(fake_heap_start);
    if (used >= heap && arena <= heap) used = used - heap + arena;
    r.load[2] = total && used * 100 / total < 97 ? (int)(used * 100 / total) : -1;
    return r;
}
void end() {
    if (!open) return;
    for (int i = 0; i < 3; i++)
        if (std::exchange(session_ok[i], false)) clkrstCloseSession(&session[i]);
    if (std::exchange(clocks, false)) clkrstExit();
#ifndef __SWITCH2__
    if (std::exchange(gpu_ok, false)) nvClose(gpu), nvExit();
#endif
    open = false;
}
}  // namespace gbxread
