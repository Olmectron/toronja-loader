// Ending a game so that the Homebrew loader can start another program in this process: nx2-flow again after "Close the game".
//
// The loader puts the next program in the same process, with the same heap. A thread left behind would run on over it, or wait on
// an address that is the next program's by then; a stack left mapped, or memory the GPU or a service still has, can't be touched by it.
// Horizon has no call that ends another thread, so they end themselves: the calls every thread waits in (condvarWaitTimeout,
// svcSleepThread, svcWaitSynchronization) are wrapped at the link (build_switch.py, -Wl,--wrap), and once end_threads() has begun they
// wake and call threadExit. What a thread held is never given back, so the caller only uses locks that nobody waits with.
// clean() then looks at the heap page by page; a "no" from either means: end the process, as always before.
#include "leave_switch.h"
#include "rt.h"

#include <switch.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
Result __real_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack, size_t size, int prio, int core);
Result __real_threadClose(Thread *t);
Result __real_condvarWaitTimeout(CondVar *c, Mutex *m, u64 timeout);
Result __real_svcWaitSynchronization(s32 *index, const Handle *handles, s32 count, u64 timeout);
void __real_svcSleepThread(s64 ns);
void NX_NORETURN __real___nx_exit(Result rc, LoaderReturnFn back);
Result __real_viOpenDisplay(const char *name, ViDisplay *display);
}

namespace {
struct Slot {
    Thread *thread = nullptr;
    ThreadFunc entry = nullptr;
    std::atomic<CondVar *> waits{nullptr};  // the condition variable it is waiting on
    std::atomic<bool> stays{false};         // (stay(): it ends when its own work does)
};
constexpr int k_slots = 512;
Slot slots[k_slots];
Mutex slots_lock;
u8 *wipe_from, *wipe_to;  // the heap this program has used: zeros for the next one
std::atomic<bool> ending{false};
thread_local int my_slot = -1;  // -1: not looked for; k_slots: none (the main thread)
thread_local bool stays = false;
thread_local void (*last_words)() = nullptr;

int slot_of_this() {
    if (my_slot >= 0) return my_slot;
    const Thread *const self = threadGetSelf();
    mutexLock(&slots_lock);
    my_slot = k_slots;
    for (int i = 0; i < k_slots; i++)
        if (self && slots[i].thread == self) my_slot = i;
    mutexUnlock(&slots_lock);
    return my_slot;
}
bool must_end() { return ending.load() && !stays && slot_of_this() < k_slots; }
[[noreturn]] void end_this() {
    stays = true;  // (what it calls from here on may wait)
    if (last_words) last_words();
    threadExit();
}
bool ended(const Slot &s) {
    s32 index;
    return R_SUCCEEDED(__real_svcWaitSynchronization(&index, &s.thread->handle, 1, 0));
}
}  // namespace

extern "C" {
Result __wrap_threadCreate(Thread *t, ThreadFunc entry, void *arg, void *stack, size_t size, int prio, int core) {
    Result rc = __real_threadCreate(t, entry, arg, stack, size, prio, core);
#ifdef RECOMP_EMULATOR
    // (game_module.cpp: the test build. The emulator leaves memory the GPU had as the GPU's after it is given back, and refuses a stack
    // there: all such memory that a stack would get is kept, so that the next is elsewhere)
    for (int k = 0; k < 4096 && R_FAILED(rc) && !stack; k++) {
        const size_t whole = ((size + 0xfff) & ~(size_t)0xfff) + 0x4000;
        u8 *at = (u8 *)aligned_alloc(0x1000, whole);
        MemoryInfo info{};
        u32 page;
        if (!at) break;
        bool marked = false;
        for (u8 *q = at; q < at + whole && !marked; q = (u8 *)(info.addr + info.size))
            if (R_FAILED(svcQueryMemory(&info, &page, (u64)q))) break;
            else marked = info.attr != 0;
        if (marked) continue;
        free(at);
        rc = __real_threadCreate(t, entry, arg, stack, size, prio, core);
        if (R_FAILED(rc)) (void)aligned_alloc(0x1000, whole);
    }
#endif
    if (R_FAILED(rc)) {  // (the C++ library says only "Not enough space")
        LOG("[process] a thread was refused: %08x, a stack of %zu KB, priority %d, core %d\n", rc, size >> 10, prio, core);
        return rc;
    }
    mutexLock(&slots_lock);
    for (Slot &s : slots)
        if (!s.thread) {
            s.entry = entry, s.waits = nullptr, s.stays = false, s.thread = t;
            break;
        }
    mutexUnlock(&slots_lock);
    return rc;
}

Result __wrap_threadClose(Thread *t) {
    mutexLock(&slots_lock);
    for (Slot &s : slots)
        if (s.thread == t) s.thread = nullptr;
    mutexUnlock(&slots_lock);
    return __real_threadClose(t);
}

Result __wrap_condvarWaitTimeout(CondVar *c, Mutex *m, u64 timeout) {
    const int at = slot_of_this();
    if (at == k_slots || stays) return __real_condvarWaitTimeout(c, m, timeout);
    slots[at].waits = c;  // (before the look at `ending`: end_threads sets that and then reads this)
    if (!ending) {
        const Result rc = __real_condvarWaitTimeout(c, m, timeout);
        slots[at].waits = nullptr;
        if (!ending) return rc;
    }
    slots[at].waits = nullptr;
    mutexUnlock(m);
    end_this();
}

Result __wrap_svcWaitSynchronization(s32 *index, const Handle *handles, s32 count, u64 timeout) {
    if (timeout && must_end()) end_this();
    const Result rc = __real_svcWaitSynchronization(index, handles, count, timeout);
    if (timeout && must_end()) end_this();
    return rc;
}

void __wrap_svcSleepThread(s64 ns) {
    constexpr s64 k_slice = 100000000;
    while (ns > k_slice) {
        if (must_end()) end_this();
        __real_svcSleepThread(k_slice);
        ns -= k_slice;
    }
    if (must_end()) end_this();
    __real_svcSleepThread(ns);
}
}

// The console opens a display once in a process, and libnx has it open for its window: asked for again, "already open" (0x1272, a Switch 1),
// which the emulators don't say. So who asks for the same one gets the one there is: frontend_switch.cpp hears the display's VBlanks with it.
extern "C" Result __wrap_viOpenDisplay(const char *name, ViDisplay *display) {
    static ViDisplay one;
    if (one.initialized && !strcmp(one.display_name.data, name)) {
        *display = one;
        return 0;
    }
    const Result rc = __real_viOpenDisplay(name, display);
    if (R_SUCCEEDED(rc) && !one.initialized) one = *display;
    return rc;
}

// The last thing libnx does here: back to the loader. The next program's C library takes memory that its heap gives for the first time
// as zeros already (newlib's calloc), and a game leaves gigabytes of its own there: nx2-flow ended in a data abort as it started.
extern "C" void NX_NORETURN __wrap___nx_exit(Result rc, LoaderReturnFn back) {
    if (wipe_from) memset(wipe_from, 0, wipe_to - wipe_from);
    __real___nx_exit(rc, back);
}

namespace leave {

void stay() {
    stays = true;
    if (const int at = slot_of_this(); at < k_slots) slots[at].stays = true;
}
void at_end(void (*fn)()) { last_words = fn; }

bool end_threads(int wait_ms, std::string &why) {
    ending = true;
    for (int ms = 0; ms < wait_ms; ms += 5) {
        bool left = false;
        for (Slot &s : slots) {
            if (!s.thread || s.stays || ended(s)) continue;
            left = true;
            if (CondVar *c = s.waits) condvarWakeAll(c);
            svcCancelSynchronization(s.thread->handle);
        }
        if (!left) return true;
        __real_svcSleepThread(5000000);
    }
    // (where each is, for the log: addresses in this program, as in its .elf)
    MemoryInfo mi = {};
    u32 page;
    svcQueryMemory(&mi, &page, (u64)&__wrap_svcSleepThread);  // (__start__ is a number to the linker, 0 here: the code's first page is asked for)
    const u64 base = mi.addr;
    int n = 0;
    why.clear();
    for (Slot &s : slots) {
        if (!s.thread || s.stays || ended(s) || ++n > 8) continue;
        char b[160];
        ThreadContext c = {};
        const bool paused = R_SUCCEEDED(svcSetThreadActivity(s.thread->handle, ThreadActivity_Paused));
        if (paused) svcGetThreadContext3(&c, s.thread->handle);
        std::string callers;  // by the frame pointers, as far as they can be read
        for (u64 fp = c.fp, i = 0; paused && i < 10 && fp && !(fp & 7); i++) {
            MemoryInfo m = {};
            if (R_FAILED(svcQueryMemory(&m, &page, fp)) || !(m.perm & Perm_R) || fp + 16 > m.addr + m.size) break;
            const u64 *const f = (const u64 *)fp;
            char a[24];
            snprintf(a, sizeof a, " %llx", (unsigned long long)(f[1] - base));
            callers += a;
            if (f[0] <= fp) break;
            fp = f[0];
        }
        if (paused) svcSetThreadActivity(s.thread->handle, ThreadActivity_Runnable);
        snprintf(b, sizeof b, "%sa thread didn't end: start %llx, at %llx from %llx%s", n > 1 ? "; " : "", (unsigned long long)((u64)s.entry - base),
                 (unsigned long long)(c.pc.x - base), (unsigned long long)(c.lr - base), s.waits ? ", waiting on a condition" : "");
        why += b;
        if (!callers.empty()) why += ", called from" + callers;
    }
    return false;
}

bool clean(std::string &why) {
    for (Slot &s : slots)
        if (Thread *const t = s.thread) {
            if (!ended(s)) return why = "a thread is still running", false;
            s.thread = nullptr;
            __real_threadClose(t);
        }
    if (!envHasHeapOverride()) return why = "the heap isn't the loader's", false;
    const u64 from = (u64)envGetHeapOverrideAddr(), to = from + envGetHeapOverrideSize();
    for (u64 at = from; at < to;) {
        MemoryInfo m;
        u32 page;
        if (R_FAILED(svcQueryMemory(&m, &page, at))) return why = "svcQueryMemory failed", false;
        if (m.perm != Perm_Rw || m.attr) {
            char b[128];
            snprintf(b, sizeof b, "%llx bytes of the heap at +%llx are still lent (type %x, permission %x, attributes %x)", (unsigned long long)m.size,
                     (unsigned long long)(m.addr > from ? m.addr - from : 0), m.type, m.perm, m.attr);
            return why = b, false;
        }
        at = m.addr + m.size;
    }
    // (all of it, not up to sbrk(0): free() gives the end back with a negative sbrk, and what the game left there would stay)
    wipe_from = (u8 *)from, wipe_to = (u8 *)to;
    return true;
}

}  // namespace leave

