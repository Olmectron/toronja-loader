// A sampling profiler for the console (switch.txt: profile = 1): a thread pauses the threads that registered (prof_register: the GPU
// thread, the game's thread) a thousand times a second, reads where each one was (its PC, and the caller from LR), and every 10 s puts
// the most frequent places in the log as offsets from prof_anchor. On the PC, tools/switch/prof_symbols.py names them from the build's
// .elf. Where the time of the frame goes when no part of the code measures itself: the GPU thread was busy 21 ms a frame in game K's
// first level, 5 of them in gl_draw (2026-12-01). The threads register at their start whether it runs or not (a handle kept), so the
// in-game menu's "Measure CPU" can start it and stop it while the game runs.
#include <exception>
#include <switch.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "rt.h"

extern "C" void prof_anchor() {}

namespace prof {
namespace {
struct Target {
    Handle h;
    std::string name;
    std::unordered_map<u64, u32> pcs, callers;
    u32 samples = 0, missed = 0;
};
std::mutex m;
std::vector<Target> targets;
std::atomic<bool> running{false};
std::thread sampler;

void report() {
    const u64 anchor = (u64)&prof_anchor;
    std::lock_guard<std::mutex> lk(m);
    for (Target &t : targets) {
        if (!t.samples) continue;
        for (int which = 0; which < 2; which++) {
            auto &map = which ? t.callers : t.pcs;
            std::vector<std::pair<u64, u32>> v(map.begin(), map.end());
            std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second > b.second; });
            std::string line;
            char one[48];
            for (size_t i = 0; i < v.size() && i < 40; i++) {
                snprintf(one, sizeof one, " %llx:%u", (unsigned long long)(v[i].first - anchor), v[i].second);
                line += one;
            }
            LOG("[prof] %s %s, %u samples (%u missed), anchor %llx:%s\n", t.name.c_str(), which ? "callers" : "places", t.samples, t.missed,
                (unsigned long long)anchor, line.c_str());
            map.clear();
        }
        t.samples = t.missed = 0;
    }
}

void sample_loop() {
    u64 last_report = armGetSystemTick();
    while (running) {
        svcSleepThread(1000000);  // 1 ms
        {
            std::lock_guard<std::mutex> lk(m);
            for (Target &t : targets) {
                if (R_FAILED(svcSetThreadActivity(t.h, ThreadActivity_Paused))) {
                    t.missed++;
                    continue;
                }
                ThreadContext ctx;
                Result rc = 1;
                for (int tries = 0; tries < 20 && R_FAILED(rc); tries++) {
                    rc = svcGetThreadContext3(&ctx, t.h);
                    if (R_FAILED(rc)) svcSleepThread(10000);
                }
                svcSetThreadActivity(t.h, ThreadActivity_Runnable);
                if (R_FAILED(rc)) {
                    t.missed++;
                    continue;
                }
                // (a sample in a 16-byte bucket: four instructions in one count)
                t.pcs[ctx.pc.x & ~0xfull]++;
                t.callers[ctx.lr & ~0xfull]++;
                t.samples++;
            }
        }
        if (armTicksToNs(armGetSystemTick() - last_report) >= 10000000000ull) {
            last_report = armGetSystemTick();
            report();
        }
    }
}
}  // namespace

void register_current(const char *name) {
    std::lock_guard<std::mutex> lk(m);
    targets.push_back({threadGetCurHandle(), name});
}

void start() {
    if (running) return;
    running = true;
    try {
        sampler = std::thread(sample_loop);
    } catch (const std::exception &e) {  // (no memory for its stack: the game is worth more than its samples)
        running = false;
        LOG("[prof] no thread to sample with: %s\n", e.what());
        return;
    }
    LOG("[prof] sampling the registered threads every 1 ms (anchor %llx)\n", (unsigned long long)(u64)&prof_anchor);
}
void stop() {
    if (!running) return;
    running = false;
    sampler.join();
    report();  // (what it has since the last 10 s)
    LOG("[prof] stopped\n");
}
}  // namespace prof
