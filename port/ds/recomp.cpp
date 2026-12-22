// The ARM9 as recompiled C (tools/ds/recomp_ds.py), with the interpreter for what isn't: the program's overlays, the BIOS, and the
// instructions of other modes. Built with DS_RECOMP and the generated code's directory on the include path (its cpu.h).
//
// The recompiled code keeps the time: rt_ticks goes down as it loops, and rt_preempt brings the rest of the machine up to it a slice at
// a time (sys_advance: the ARM7, the lines' events, the timers), then takes an interrupt if one is due. An interrupt runs in the
// interpreter from the BIOS's vector, which calls the program's handler; a call from interpreted code to a recompiled function runs the
// recompiled one, so the handler's work is in C too.
//
// The game's threads: the program switches between them itself (its OS's context switch, or an interrupt that returns into another
// thread), which C code on one host stack can't follow. Each of the game's threads runs on a host thread of its own, one at a time: when
// the interpreter sees the program return from an exception into another stack, the host thread whose game thread had that stack goes on,
// and this one waits until its own stack comes back. A thread not seen before gets a new host thread.
#ifdef DS_RECOMP
#include "ds.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include "cpu.h"  // (the generated code's)

#include <pthread.h>
#include <time.h>

#include <algorithm>
#include <map>
#include <condition_variable>
#include <mutex>
#include <vector>

#ifdef __SWITCH__
extern "C" u32 svcSetThreadCoreMask(u32 handle, s32 core, u32 mask);
#endif
extern "C" {
extern const GuestEntry guest_entries[];
extern const u32 guest_entry_count;
extern const DsOverlay ds_overlays[];
extern const u32 ds_overlay_count;
u8 **ds_pt;
int rt_ticks;
volatile u32 rt_preempt_flag;
}

namespace ds {

static Ds *D;
static u64 interp_steps;  // instructions the interpreter ran (for the log)
static CPU rc;  // the recompiled code's registers: the running thread's (only one runs at a time)
static const int SLICE = 256;

// ---------------------------------------------------------------- memory, registers
extern "C" u32 ds_rd_slow(u32 a, int size) {
    Cpu &c = D->c9;
    const u32 v = size == 1 ? rd8_io(c, a) : size == 2 ? rd16_io(c, a) : rd32_io(c, a);
    return v;
}
extern "C" void ds_wr_slow(u32 a, u32 v, int size) {
    Cpu &c = D->c9;
    if (size == 1) wr8_io(c, a, (u8)v);
    else if (size == 2) wr16_io(c, a, (u16)v);
    else wr32_io(c, a, v);
}

// the recompiled code's registers to the interpreter's, which goes on at pc (bit 0: Thumb)
static void to_c9(u32 pc) {
    Cpu &c = D->c9;
    memcpy(c.r, rc.r, 15 * 4);
    c.r[15] = pc & ~1u;
    c.cpsr = (c.cpsr & 0x07ffffdfu) | (rc.nf & 1) << 31 | (rc.zf & 1) << 30 | (rc.cf & 1) << 29 | (rc.vf & 1) << 28 | (rc.qf & 1) << 27 |
             (pc & 1) << 5;
}
static void from_c9() {
    const Cpu &c = D->c9;
    memcpy(rc.r, c.r, 15 * 4);
    rc.nf = c.cpsr >> 31;
    rc.zf = (c.cpsr >> 30) & 1;
    rc.cf = (c.cpsr >> 29) & 1;
    rc.vf = (c.cpsr >> 28) & 1;
    rc.qf = (c.cpsr >> 27) & 1;
    rc.pc = c.r[15] | ((c.cpsr >> 5) & 1);
}
static u32 sys_sp() {  // the stack pointer of the system mode (the game's threads)
    const Cpu &c = D->c9;
    const u32 m = c.cpsr & 0x1f;
    return m == M_SYS || m == M_USR ? c.r[13] : c.bank13[0];
}

// ---------------------------------------------------------------- the recompiled functions
// An overlay's: several are loaded at the same addresses, one at a time, so an entry runs only while the code in memory is its
// overlay's (two words where it starts, eight where the overlay does). Checked at every call through here; the calls within an
// overlay go straight from one of its functions to the next.
static inline u32 mem_word(u32 a) {
    const u8 *p = ds_pt[a >> 12];
    u32 v = 0;
    if (p) memcpy(&v, p + (a & 0xffc), 4);
    return v;
}
static bool ov_here(const DsOverlay &o, u32 i) {
    const u32 a = o.entries[i].addr & ~1u;
    if (mem_word(a) != o.sig[2 * i] || mem_word(a + 4) != o.sig[2 * i + 1]) return false;
    for (int k = 0; k < 8; k++)
        if (mem_word(o.ram + 4 * k) != o.head[k]) return false;
    return true;
}
static u32 ov_lo = ~0u, ov_hi;  // (the overlays' span)
static const GuestEntry *ov_lookup(u32 a) {
    if (a < ov_lo || a >= ov_hi) return nullptr;
    static struct { u32 a; u32 o, i; } cache[4096];
    auto &k = cache[(a >> 1) & 4095];
    if (k.a == a && ov_here(ds_overlays[k.o], k.i)) return &ds_overlays[k.o].entries[k.i];
    for (u32 n = 0; n < ds_overlay_count; n++) {
        const DsOverlay &o = ds_overlays[n];
        if ((a & ~1u) < o.ram || (a & ~1u) >= o.ram + o.size) continue;
        u32 lo = 0, hi = o.count;
        while (lo < hi) {
            const u32 mid = (lo + hi) / 2;
            if (o.entries[mid].addr < a) lo = mid + 1;
            else hi = mid;
        }
        if (lo < o.count && o.entries[lo].addr == a && ov_here(o, lo)) {
            k.a = a, k.o = n, k.i = lo;
            return &o.entries[lo];
        }
    }
    return nullptr;
}
static const GuestEntry *lookup(u32 a) {
    static struct { u32 a; const GuestEntry *e; } cache[4096];
    auto &k = cache[(a >> 1) & 4095];
    if (k.a == a && k.e) return k.e;
    u32 lo = 0, hi = guest_entry_count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (guest_entries[mid].addr < a) lo = mid + 1;
        else hi = mid;
    }
    const GuestEntry *e = lo < guest_entry_count && guest_entries[lo].addr == a ? &guest_entries[lo] : nullptr;
    if (e) k.a = a, k.e = e;
    return e ? e : ov_lookup(a);
}

// ---------------------------------------------------------------- the game's threads
struct Fiber {
    int id;
    u32 key;       // waiting: the system stack pointer of its thread when the program left it
    bool waiting;  // for its stack to come back
    pthread_t th;
    uintptr_t top = 0;  // its host stack's start, and how deep it has gone (8 MiB: the end)
    size_t deepest = 0;
};
static std::vector<Fiber *> fibers;
static std::mutex mtx;
static std::condition_variable cv;
static int running;     // the host thread that runs: 0 the frontend's, else a fiber's id
static int resume_id;   // the fiber that ended the last frame
static Fiber *cur;
static int switches;

static bool quitting;  // (the game closing: each fiber's thread ends where it waits)
static void wait_for(int id) {
    std::unique_lock<std::mutex> l(mtx);
    cv.wait(l, [&] { return running == id || (quitting && id != 0); });
    if (quitting && id != 0) {
        l.unlock();
        pthread_exit(nullptr);  // (none of them may outlive the program: one woken after it was unloaded would run code no longer there)
    }
}
static void hand_to(int to, int me) {
    {
        std::lock_guard<std::mutex> l(mtx);
        running = to;
    }
    cv.notify_all();
    wait_for(me);
}

static void *fiber_main(void *arg);
static Fiber *new_fiber() {
    Fiber *f = new Fiber{(int)fibers.size() + 1, sys_sp(), false, {}};
    fibers.push_back(f);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8 << 20);
    pthread_create(&f->th, &a, fiber_main, f);
    pthread_attr_destroy(&a);
    return f;
}

// The program returned from an exception into the system mode: into another thread, if the system mode's stack isn't what it was
// when the processor left that mode (before: the interrupted or switching thread's; a context switch loads the system mode's
// registers from another mode, ldm ^, before it returns)
static void maybe_switch(u32 before) {
    const u32 sp = sys_sp();
    if (sp == before) return;
    cur->key = before;
    Fiber *to = nullptr;
    for (Fiber *f : fibers)
        if (f != cur && f->waiting && f->key == sp) {
            to = f;
            break;
        }
    if (!to) {
        to = new_fiber();
        if (fibers.size() < 40) log("[recomp] a new thread at %08x (sp %08x): %d host threads\n", D->c9.r[15], sp, (int)fibers.size());
    }
    Fiber *me = cur;
    me->waiting = true;
    to->waiting = false;
    switches++;
    hand_to(to->id, me->id);
    cur = me;
    me->waiting = false;
}

static void on_frame_end(Ds &) {
    Fiber *me = cur;
    resume_id = me->id;
    hand_to(0, me->id);
    cur = me;
}

// ---------------------------------------------------------------- interrupts, waiting
static bool irq_ready() {
    const Cpu &c = D->c9;
    return c.ime && irq_pending(c) && !(c.cpsr & 0x80);
}
static void wait_halt() {
    Cpu &c = D->c9;
    while (!irq_pending(c)) sys_advance(*D, 64);
    c.halted = false;
}

// DS_INTERP_HIST=1: the addresses the interpreter ran most, with the report every 300 frames (what is left to make C)
static bool hist_on = getenv("DS_INTERP_HIST") != nullptr;
static std::map<u32, u64> hist;
void dump_hist_9() {
    std::vector<std::pair<u64, u32>> v;
    for (auto &k : hist) v.push_back({k.second, k.first});
    std::sort(v.rbegin(), v.rend());
    for (size_t i = 0; i < v.size() && i < 60; i++) log("[hist9] %08x %llu\n", v[i].second, (unsigned long long)v[i].first);
    hist.clear();
}
static void interp(u32 stop, u32 stop_sp, u32 stop_mode, bool leave = false);
// A handler running as C (deliver_irq), and whether the interrupt has already returned in it: the OS's switch at its end,
// by the interpreter, loading this thread's registers again. The C then goes no further (rt_dispatch hands back) and comes
// back to deliver_irq, rather than running the thread on top of the handler (a host stack that grew an interrupt at a time).
static thread_local int irq_depth;
static thread_local bool irq_back;

// an interrupt, taken where the program goes on (rc: its registers)
// The BIOS's part (bios.cpp's irq9: stmfd sp!, {r0-r3, r12, lr}; r0 = the DTCM's end; a call to the handler at its last word;
// ldmfd sp!, {r0-r3, r12, lr}; subs pc, lr, #4) is done here, the handler run as C. Its return may load another thread's registers
// (the OS's switch, on the interrupt's stack): then that thread goes on (maybe_switch), this one when it's switched back to.
static void deliver_irq(u32 resume, bool can_leave = false) {
    to_c9(resume);
    Cpu &c = D->c9;
    const u32 mode = c.cpsr & 0x1f;
    take_irq(c);
    const u32 top = (c.dtcm_reg & ~0xfffu) + 0x4000;
    const u32 h = rd32(c, top - 4);
    const GuestEntry *e = lookup(h);
    if (!e) {  // (a handler that isn't C: the BIOS's code, by the interpreter)
        static int n;
        if (n++ < 8) log("[recomp] an interrupt handler not recompiled: %08x\n", h);
        interp(resume, 0, mode);
        return;
    }
    u32 sp = c.r[13] - 24;
    const u32 saved[6] = {c.r[0], c.r[1], c.r[2], c.r[3], c.r[12], c.r[14]};
    for (int i = 0; i < 6; i++) wr32(c, sp + 4 * i, saved[i]);
    c.r[13] = sp;
    c.r[0] = top;
    c.r[14] = 0xffff003c;  // (the BIOS's ldmfd, after its call)
    c.r[15] = h & ~1u;
    c.cpsr = (c.cpsr & ~0x20u) | (h & 1) << 5;
    from_c9();
    irq_depth++;
    const bool back_before = irq_back;
    irq_back = false;
    e->fn(&rc, e->entry);
    // (a handler can call through a register with its own return address, `ldr lr, =x ; bx r0`: the function returns to x, code of
    // its own, and the C comes back here with it to run)
    // (The handler's end may have done the return itself: the OS's switch, `subs pc, lr` or an ldm with the state, by the
    // interpreter. The processor isn't in the interrupt's mode then, and this thread's own registers are back when it comes here:
    // it goes on where it was.)
    for (int k = 0; (rc.pc & ~1u) != 0xffff003c && (D->c9.cpsr & 0x1f) == M_IRQ && !irq_back && k < 64; k++) rt_dispatch(&rc, 0);
    irq_depth--;
    irq_back = back_before;
    if ((D->c9.cpsr & 0x1f) != M_IRQ) {
        if (!can_leave && (rc.pc != resume || (D->c9.cpsr & 0x1f) != mode)) {
            to_c9(rc.pc);
            interp(resume, 0, mode);
        }
        return;
    }
    to_c9(rc.pc);
    if ((rc.pc & ~1u) != 0xffff003c) {
        static int n;
        if (n++ < 8) log("[recomp] an interrupt handler came back at %08x, not to the BIOS\n", rc.pc);
        interp(resume, 0, mode);
        return;
    }
    sp = c.r[13];
    c.r[0] = rd32(c, sp), c.r[1] = rd32(c, sp + 4), c.r[2] = rd32(c, sp + 8), c.r[3] = rd32(c, sp + 12);
    c.r[12] = rd32(c, sp + 16), c.r[14] = rd32(c, sp + 20);
    c.r[13] = sp + 24;
    const u32 ret = c.r[14] - 4;
    const u32 spsr = c.spsr, was = c.cpsr & 0x1f;
    set_mode(c, spsr & 0x1f);
    c.cpsr = spsr;
    c.r[15] = ret & ~1u;
    const u32 now = c.cpsr & 0x1f;
    if (now != was && (now == M_SYS || now == M_USR)) maybe_switch(c.left_sp);
    if (!can_leave && ((c.r[15] | ((c.cpsr >> 5) & 1)) != resume || (c.cpsr & 0x1f) != mode)) {
        interp(resume, 0, mode);  // (loaded elsewhere, for a caller that can only go on where it was)
        return;
    }
    from_c9();
}

// The interpreter, from c9's state, until it comes to stop (with bit 0: Thumb) in stop_mode (0: any), with the stack no deeper than
// stop_sp (0: any). Calls into recompiled functions run them. With leave, also once a return from an exception mode (a thread's
// context loaded, by the OS), once the thread comes back to recompiled code (where it was saved, or the return from there): the
// caller goes on there itself, rather than this running the thread on top of the host stack it had (which, a switch at a time,
// grew until it overflowed).
static void interp(u32 stop, u32 stop_sp, u32 stop_mode, bool leave) {
    Cpu &c = D->c9;
    // (from at least one instruction: code entered at its own return address, such as a thread's first instruction with lr
    // pointing at it, would stop at once and be entered again)
    bool loaded = false;
    for (bool first = true;; first = false) {
        const u32 T = (c.cpsr >> 5) & 1;
        const u32 pc = c.r[15] | T;
        if (loaded && lookup(pc)) break;
        if (!first && pc == stop && (!stop_mode || (c.cpsr & 0x1f) == stop_mode) && (!stop_sp || c.r[13] >= stop_sp)) break;
        if (c.halted) wait_halt();
        if (irq_ready()) {  // (the BIOS's part and the handler as C here too: deliver_irq)
            // (Whatever thread the handler leaves loaded goes on here, in this loop, as when the interpreter took the interrupt
            // itself: run in a nested interpreter until this one's thread came back, a switch at a time nested deeper, the host stack
            // grew some 20 KiB every five seconds in a level.)
            const u32 m0 = c.cpsr & 0x1f;
            from_c9();
            deliver_irq(pc, true);
            to_c9(rc.pc);
            if (leave && ((c.r[15] | ((c.cpsr >> 5) & 1)) != pc || (c.cpsr & 0x1f) != m0)) loaded = true;
            continue;
        }
        const u32 mode = c.cpsr & 0x1f;
        cpu_step(c);
        interp_steps++;
        if (hist_on) hist[pc]++;
        if (--rt_ticks < 0) {
            rt_ticks += SLICE;
            sys_advance(*D, SLICE);
        }
        const u32 now = c.cpsr & 0x1f;
        if (now != mode && (now == M_SYS || now == M_USR) && mode != M_SYS && mode != M_USR) {
            if (irq_depth) irq_back = true;
            maybe_switch(c.left_sp);
            if (leave) loaded = true;
        }
        // a call into a recompiled function
        const u32 next = (pc & ~1u) + (T ? 2 : 4);
        if (c.r[15] != next && c.r[14] == (next | T)) {
            const u32 to = c.r[15] | ((c.cpsr >> 5) & 1);
            if (const GuestEntry *e = lookup(to)) {
                from_c9();
                e->fn(&rc, e->entry);
                to_c9(rc.pc);
            }
        }
    }
    from_c9();
}

// ---------------------------------------------------------------- what the generated code calls
static u32 dlog[16];
static unsigned dlog_n;
extern "C" void rt_dispatch(CPU *c, u32) {
    if (irq_back) return;  // (the interrupt returned in its handler: back to deliver_irq)
    dlog[dlog_n++ & 15] = c->pc;
    if (cur && cur->top) {
        const size_t used = cur->top - (uintptr_t)__builtin_frame_address(0);
        if (used > cur->deepest) {
            // DS_STACKLOG=<KiB>: from that depth on, where the host stack went deeper (each 16 KiB more)
            static size_t told = getenv("DS_STACKLOG") ? (size_t)atoi(getenv("DS_STACKLOG")) << 10 : 0;
            if (told && used > told) {
                told = used + (16 << 10);
                log("[stack] %zu KiB: at %08x lr %08x sp %08x; dispatched", used >> 10, c->pc, c->r[14], c->r[13]);
                for (int i = 1; i <= 16; i++) log(" %08x", dlog[(dlog_n - i) & 15]);
                log("\n");
#ifdef _WIN32
                void *fr[62];
                const int nf = CaptureStackBackTrace(0, 62, fr, nullptr);
                log("[stack] host:");
                for (int i = 0; i < nf; i++) log(" %llx", (unsigned long long)((char *)fr[i] - (char *)GetModuleHandleA(nullptr)));
                log("\n");
#endif
            }
            cur->deepest = used;
        }
    }
    static const int trace_n = getenv("DS_RTRACE") ? atoi(getenv("DS_RTRACE")) : 0;
    if ((int)dlog_n < trace_n)
        log("[dispatch] %08x lr %08x sp %08x r0 %08x %s\n", c->pc, c->r[14], c->r[13], c->r[0], lookup(c->pc) ? "" : "(interpreted)");
    if (const GuestEntry *e = lookup(c->pc)) {
        e->fn(c, e->entry);
        return;
    }
    // not recompiled (an overlay, the BIOS): the interpreter, until it returns
    to_c9(c->pc);
    interp(c->r[14], c->r[13], D->c9.cpsr & 0x1f);
}

extern "C" void rt_preempt(CPU *c) {
    rt_ticks += SLICE;
    sys_advance(*D, SLICE);
    if (irq_ready()) deliver_irq(c->pc, true);
}

extern "C" void rt_interp1(CPU *, u32 addr, u32 word) {
    to_c9(addr);
    cpu_exec_arm(D->c9, word);
    interp_steps++;
    from_c9();
    if (D->c9.halted) wait_halt();
    if (irq_ready()) deliver_irq(addr + 4, true);  // (the generated code checks pc after this, as after the others)
}

extern "C" void rt_interp_until(CPU *, u32 addr, u32 stop) {
    to_c9(addr);
    interp(stop, 0, 0, true);
}

extern "C" void rt_svc(CPU *c, u32 imm) {
    const u32 n = imm > 0xff ? (imm >> 16) & 0xff : imm;
    const u32 next = c->pc;
    Cpu &k = D->c9;
    for (;;) {
        to_c9(next);
        const bool done = bios_swi(k, n);
        from_c9();
        if (done) break;
        // waiting for an interrupt (IntrWait): the BIOS takes it with interrupts on
        wait_halt();
        if (k.ime && irq_pending(k)) {
            const u32 cpsr = k.cpsr;
            k.cpsr &= ~0x80u;
            deliver_irq(next);
            k.cpsr = (k.cpsr & ~0x80u) | (cpsr & 0x80);
        }
    }
    rc.pc = next;
    if (k.halted) wait_halt();
    if (irq_ready()) deliver_irq(next, true);
}

extern "C" void rt_undefined(CPU *c, u32 addr, u32 word) {
    static int told;
    if (told++ < 20) log("[recomp] an undefined instruction %08x at %08x (lr %08x)\n", word, addr, c->r[14]);
}

// ---------------------------------------------------------------- the frontend's
static void *fiber_main(void *arg) {
#ifdef __SWITCH__
    svcSetThreadCoreMask(0xFFFF8000u, 0, 1);  // (core 0, the main thread's: the others draw and present)
#endif
    Fiber *f = (Fiber *)arg;
    f->top = (uintptr_t)__builtin_frame_address(0);
    wait_for(f->id);
    cur = f;
    from_c9();
    for (;;) rt_dispatch(&rc, 0);
    return nullptr;
}

static void *watch_main(void *) {
    for (;;) {
        struct timespec ts = {2, 0};
        nanosleep(&ts, nullptr);
        const Cpu &c = D->c9;
        fprintf(stderr, "[watch] frame %u line %u, fiber %d; rc.pc %08x lr %08x sp %08x; c9 pc %08x cpsr %08x halted %d; ie %08x if %08x ime %u\n",
                (unsigned)D->frame, D->vcount, running, rc.pc, rc.r[14], rc.r[13], c.r[15], c.cpsr, c.halted, c.ie, c.iflags, c.ime);
        for (int i = 0; i < 16; i++) fprintf(stderr, " %08x", dlog[(dlog_n + i) & 15]);
        fprintf(stderr, "\n");
    }
    return nullptr;
}

void recomp_init(Ds &d) {
    if (getenv("DS_WATCH")) {
        pthread_t t;
        pthread_create(&t, nullptr, watch_main, nullptr);
    }
    D = &d;
    ds_pt = d.c9.pt;
    d.frame_end = on_frame_end;
    rt_ticks = SLICE;
    sys_start(d);
    u32 ov_entries = 0;
    for (u32 n = 0; n < ds_overlay_count; n++) {
        const DsOverlay &o = ds_overlays[n];
        ov_lo = std::min(ov_lo, o.ram), ov_hi = std::max(ov_hi, o.ram + o.size);
        ov_entries += o.count;
    }
#ifdef DS_RECOMP7
    recomp7_init(d);
#endif
    resume_id = new_fiber()->id;
    log("[recomp] %u recompiled entries, and %u in %u overlays\n", guest_entry_count, ov_entries, ds_overlay_count);
}

void recomp_quit() {
    {
        std::lock_guard<std::mutex> l(mtx);
        quitting = true;
    }
    cv.notify_all();
    for (Fiber *f : fibers) pthread_join(f->th, nullptr);
    log("[recomp] the game's %d host threads ended\n", (int)fibers.size());
}

void recomp_frame(Ds &) {
    hand_to(resume_id, 0);
    static int n;
    if (++n % 300 == 0) {
        size_t deepest = 0;
        for (const Fiber *f : fibers) deepest = std::max(deepest, f->deepest);
        log("[recomp] %d host threads, %d switches in the last 300 frames; the deepest host stack %zu KiB of 8192\n", (int)fibers.size(),
            switches, deepest >> 10);
        log("[recomp] interpreted in the last 300 frames: ARM9 %llu instructions", (unsigned long long)interp_steps);
#ifdef DS_RECOMP7
        log(", ARM7 %llu (%d thread switches)", (unsigned long long)recomp7_interp_steps(), recomp7_switches());
#endif
        log("\n");
        switches = 0;
        interp_steps = 0;
        if (hist_on) {
            dump_hist_9();
#ifdef DS_RECOMP7
            void dump_hist_7();
            dump_hist_7();
#endif
        }
    }
}

}  // namespace ds
#endif
