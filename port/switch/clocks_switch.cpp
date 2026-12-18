// The console's clocks for one game (the in-game menu's Advanced > Overclocking; the user, 2026-12-08: CPU, GPU and memory easy to change
// there, the recommended ones said, more than those allowed, kept per game, a warning, nothing changed on its own, and Restore default
// options back to the system's). Through clkrst, the service clock sysmodules use (sys-clk, hoc-clk): the same sessions read the clocks
// for the watchdog's clocks line. Not on the Switch 2: its clocks are not this console's.
//
// What is known and what isn't (2026-12-08):
// - The rates are the console's own tables (pcv): CPU 612 to 1785 MHz, GPU 76.8 to 921.6, memory 1331.2 and 1600. 1785 CPU, 460.8 GPU
//   handheld, 768 GPU docked and 1600 memory are the official maximums: the console's own performance configurations use them. The
//   steps past those are an overclocking setup's (a patched pcv, as hoc-clk's): without one the console refuses them or runs another
//   rate, which state() says (the rate read back after each request).
// - The console sets its configuration again when it docks or undocks, when its fast-load mode ends, and maybe after HOME: tick reads
//   the clocks every 2 s and asks again for any that changed. A clock sysmodule with a profile for this game sets its own every
//   fraction of a second: after 5 rounds in a row of putting a clock back, this stops asking for it and state() says so.
// - Putting the system's clocks back: the rates read before the first request in that mode, else the console's usual ones for it
//   (CPU 1020, GPU 307.2 handheld and 768 docked, memory 1600). Not yet measured on the console: whether clkrst's requests outlive the
//   game (release() runs before it closes, and on Restore default options).
#include "clocks_switch.h"

#include <switch.h>

#include <algorithm>
#include <mutex>

#include "rt.h"

namespace clocks {
namespace {
// MHz as shown and kept, and the console's rate in Hz
struct Step {
    int mhz;
    u32 hz;
};
const std::vector<Step> k_cpu = {{612, 612000000}, {714, 714000000}, {816, 816000000}, {918, 918000000}, {1020, 1020000000},
                                 {1122, 1122000000}, {1224, 1224000000}, {1326, 1326000000}, {1428, 1428000000}, {1581, 1581000000},
                                 {1683, 1683000000}, {1785, 1785000000}, {1887, 1887000000}, {1963, 1963500000}, {2091, 2091000000}};
const std::vector<Step> k_gpu = {{76, 76800000}, {153, 153600000}, {230, 230400000}, {307, 307200000}, {384, 384000000},
                                 {460, 460800000}, {537, 537600000}, {614, 614400000}, {691, 691200000}, {768, 768000000},
                                 {844, 844800000}, {921, 921600000}, {998, 998400000}, {1075, 1075200000}, {1152, 1152000000},
                                 {1228, 1228800000}, {1267, 1267200000}};
const std::vector<Step> k_mem = {{1331, 1331200000}, {1600, 1600000000}, {1862, 1862400000}, {2131, 2131200000}};
const std::vector<Step> &table(int d) { return d == CPU ? k_cpu : d == MEM ? k_mem : k_gpu; }
u32 hz_of(int d, int mhz) {
    for (const Step &s : table(d))
        if (s.mhz == mhz) return s.hz;
    return 0;
}

enum Module { M_CPU, M_GPU, M_MEM };  // clkrst's sessions
std::mutex m;
bool opened;
ClkrstSession sess[3];
bool sess_ok[3];
int want[COUNT];             // the game's choice, MHz (0: the system's)
u32 asked[3];                // the rate asked for each module now (0: none: the system's)
u32 own[2][3];               // the system's rate before the first request, per mode (handheld, docked) and module (0: not read)
int st[COUNT];               // state()
int fights[3];               // rounds in a row a module's clock was found changed and asked for again
bool given_up[3];
bool boost_on;
bool docked_now() { return appletGetOperationMode() == AppletOperationMode_Console; }

void open() {
    if (opened) return;
    opened = true;  // (the Switch 2 too: its clocks are read for the watchdog's line, never set)
    static const PcvModuleId mods[3] = {PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC};
    if (R_SUCCEEDED(clkrstInitialize()))
        for (int i = 0; i < 3; i++) sess_ok[i] = R_SUCCEEDED(clkrstOpenSession(&sess[i], mods[i], 3));
}
u32 get(int mod) {
    u32 hz = 0;
    if (sess_ok[mod]) clkrstGetClockRate(&sess[mod], &hz);
    return hz;
}
// the console's usual rate for a module in a mode, for one never read before a request
u32 usual(int mod, bool docked) { return mod == M_CPU ? 1020000000u : mod == M_GPU ? (docked ? 768000000u : 307200000u) : 1600000000u; }
bool near(u32 a, u32 b) { return (a > b ? a - b : b - a) < 2000000u; }  // (the console reports 1963.5 MHz as 1963500000 or so)

int domain_of(int mod, bool docked) { return mod == M_CPU ? CPU : mod == M_MEM ? MEM : docked ? GPU_DOCKED : GPU_HANDHELD; }

// each module to what the game asks for in the mode the console is in (m held). why: for the log
void apply(const char *why) {
    open();
    const bool dk = docked_now();
    for (int mod = 0; mod < 3; mod++) {
        if (!sess_ok[mod]) continue;
        const int d = domain_of(mod, dk);
        const u32 hz = want[d] ? hz_of(d, want[d]) : 0;
        if (mod == M_CPU && boost_on && hz) continue;  // (the fast-load mode's 1785 MHz meanwhile; asked again when it ends)
        if (hz) {
            if (!asked[mod] && !own[dk][mod]) own[dk][mod] = get(mod);
            const Result rc = clkrstSetClockRate(&sess[mod], hz);
            const u32 now = get(mod);
            asked[mod] = hz;
            st[d] = R_FAILED(rc) || !near(now, hz) ? 1 : given_up[mod] ? 2 : 0;
            LOG("[clocks] %s %d MHz asked for (%s): %s, runs at %u MHz\n", name(d), want[d], why,
                R_FAILED(rc) ? "refused" : "granted", now / 1000000);
            (void)rc;
        } else if (asked[mod]) {  // (the system's again)
            const u32 back = own[dk][mod] ? own[dk][mod] : usual(mod, dk);
            const Result rc = clkrstSetClockRate(&sess[mod], back);
            asked[mod] = 0, st[d] = 0, fights[mod] = 0, given_up[mod] = false;
            LOG("[clocks] %s: the system's again, %u MHz (%s, result %08x)\n", name(d), back / 1000000, why, rc);
        }
    }
}
}  // namespace

const std::vector<int> &steps(int d) {
    static std::vector<int> v[COUNT];
    if (v[d].empty())
        for (const Step &s : table(d)) v[d].push_back(s.mhz);
    return v[d];
}
int official_max(int d) { return d == CPU ? 1785 : d == GPU_HANDHELD ? 460 : d == GPU_DOCKED ? 768 : 1600; }
const char *name(int d) {
    static const char *const k[] = {"CPU", "GPU handheld", "GPU docked", "Memory"};
    return k[d];
}

void set(const int mhz[COUNT]) {
#ifdef __SWITCH2__
    (void)mhz;
#else
    std::lock_guard<std::mutex> lk(m);
    bool changed = false;
    for (int d = 0; d < COUNT; d++) {
        const int v = mhz[d] && hz_of(d, mhz[d]) ? mhz[d] : 0;
        if (v != want[d]) want[d] = v, changed = true;
    }
    if (!changed) return;
    for (int i = 0; i < 3; i++) fights[i] = 0, given_up[i] = false;
    apply("this game's choice");
#endif
}

void release() {
#ifndef __SWITCH2__
    std::lock_guard<std::mutex> lk(m);
    for (int d = 0; d < COUNT; d++) want[d] = 0;
    apply("the system's clocks back");
#endif
}

void tick() {
#ifndef __SWITCH2__
    std::lock_guard<std::mutex> lk(m);
    static int last_mode = -1;
    const bool dk = docked_now();
    if (last_mode != (int)dk) {
        const bool first = last_mode < 0;
        last_mode = dk;
        if (!first) {  // (the console set its own configuration for the new mode: the game's choice for it, and no fight counted)
            for (int i = 0; i < 3; i++) asked[i] = 0, fights[i] = 0, given_up[i] = false;
            apply(dk ? "docked" : "handheld");
            return;
        }
    }
    bool again = false;
    for (int mod = 0; mod < 3; mod++) {
        if (!asked[mod] || given_up[mod] || (mod == M_CPU && boost_on)) continue;
        const int d = domain_of(mod, dk);
        if (st[d] == 1) continue;  // (refused: asking every 2 s changes nothing)
        if (near(get(mod), asked[mod])) {
            fights[mod] = 0;
            continue;
        }
        if (++fights[mod] >= 5) {
            given_up[mod] = true, st[d] = 2;
            LOG("[clocks] %s: something else keeps setting this clock (a clock sysmodule's profile?): no longer asked for\n", name(d));
            continue;
        }
        again = true;
    }
    if (again) apply("the console had changed it");
#endif
}

void boosting(bool on) {
#ifndef __SWITCH2__
    std::lock_guard<std::mutex> lk(m);
    if (boost_on == on) return;
    boost_on = on;
    if (!on && want[CPU]) asked[M_CPU] = 0, apply("the fast-load mode ended");
#else
    (void)on;
#endif
}

void read(unsigned hz[3]) {
    std::lock_guard<std::mutex> lk(m);
    open();
    for (int i = 0; i < 3; i++) hz[i] = get(i);
}

int state(int d) {
    std::lock_guard<std::mutex> lk(m);
    return st[d];
}

int running_mhz(int d) {
    std::lock_guard<std::mutex> lk(m);
    open();
    const bool dk = docked_now();
    if ((d == GPU_HANDHELD && dk) || (d == GPU_DOCKED && !dk)) return 0;
    return (int)(get(d == CPU ? M_CPU : d == MEM ? M_MEM : M_GPU) / 1000000);
}
}  // namespace clocks
