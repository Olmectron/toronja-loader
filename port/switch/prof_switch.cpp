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
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "rt.h"
#include "trace.h"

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

// switch.txt's profile = 2, with the detailed log: where the game's code was during each slow frame (trace.h's report), by the game's own
// addresses: every sample that lay in the game's module, the last 16384. And where the GPU thread was: its place and caller, from prof_anchor
struct Sample {
    u64 at, pc, caller;  // (caller: the GPU thread's; the game's 0)
};
std::vector<Sample> ring;
u32 ring_at;
std::vector<std::pair<u64, u32>> places;  // the module's functions by host address, with the game's
u32 guest_place(u64 pc) {
    if (places.empty()) {
        u32 count;
        const GuestEntry *t = guest_table(count);
        for (u32 i = 0; i < count; i++) places.push_back({(u64)t[i].fn, function_start(t[i].addr)});
        std::sort(places.begin(), places.end());
    }
    auto it = std::upper_bound(places.begin(), places.end(), std::make_pair(pc, 0xffffffffu));
    return it == places.begin() || pc - (it - 1)->first > 0x40000 ? 0 : (it - 1)->second;
}
void frame(u64 from, u64 to) {
    std::lock_guard<std::mutex> lk(m);
    std::unordered_map<u32, u32> n;
    u32 all = 0;
    for (const Sample &s : ring)
        if (s.at >= from && s.at <= to && !s.caller)
            if (const u32 g = guest_place(s.pc)) n[g]++, all++;
    std::vector<std::pair<u32, u32>> v(n.begin(), n.end());
    std::sort(v.begin(), v.end(), [](auto &a, auto &b) { return a.second > b.second; });
    std::string line;
    char one[32];
    for (size_t i = 0; i < v.size() && i < 24; i++) snprintf(one, sizeof one, " %08x:%u", v[i].first, v[i].second), line += one;
    LOG("[frame]  the game's code, %u samples:%s\n", all, line.c_str());
    std::map<std::pair<u64, u64>, u32> gn;
    all = 0;
    for (const Sample &s : ring)
        if (s.at >= from && s.at <= to && s.caller) gn[{s.pc & ~0xfull, s.caller & ~3ull}]++, all++;
    std::vector<std::pair<std::pair<u64, u64>, u32>> g(gn.begin(), gn.end());
    std::sort(g.begin(), g.end(), [](auto &a, auto &b) { return a.second > b.second; });
    line.clear();
    char two[64];
    const u64 anchor = (u64)&prof_anchor;
    for (size_t i = 0; i < g.size() && i < 60; i++)
        snprintf(two, sizeof two, " %llx<%llx:%u", (unsigned long long)(g[i].first.first - anchor), (unsigned long long)(g[i].first.second - anchor), g[i].second), line += two;
    for (size_t at = 0; at < line.size(); at += 900) LOG("[frame]  the GPU thread, %u samples:%s\n", all, line.substr(at, 900).c_str());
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
                if (!ring.empty() && t.name == "guest") ring[ring_at++ % ring.size()] = {trace::now(), ctx.pc.x, 0};
                if (!ring.empty() && t.name == "gpu") ring[ring_at++ % ring.size()] = {trace::now(), ctx.pc.x, ctx.lr | 1};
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

void in_frames() {
    ring.resize(16384);
    trace::samples = frame;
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
