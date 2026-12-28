// (nap.h) Windows gives a thread that sleeps for a moment back at its clock's next tick, up to 15.6 ms later: nearly a whole picture. Its fine
// timer takes half a millisecond.
#ifndef DS_SEAT  // (once in the program)
#include "nap.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <chrono>
#include <thread>
#endif

namespace dsnap {
void nap() {
#ifdef _WIN32
    static thread_local const struct Timer {
        HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, 2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        ~Timer() { if (h) CloseHandle(h); }
    } timer;
    LARGE_INTEGER due;
    due.QuadPart = -500;
    if (timer.h && SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer.h, INFINITE);
    else SwitchToThread();
#else
    std::this_thread::sleep_for(std::chrono::microseconds(50));
#endif
}
}  // namespace dsnap
#endif
