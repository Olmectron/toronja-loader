// The ARM7 as recompiled C (tools/ds/recomp_ds.py: the a7_ files, with cpu7.h's names), built when the game's C has it (DS_RECOMP7).
//
// The ARM9 keeps the time (recomp.cpp); the ARM7 goes on inside it a slice at a time: sys_advance gives it cycles (arm7_run) and it
// runs until they're spent, halted, or waiting for an interrupt, then hands back. The C code can't stop halfway and return, so it runs
// on fibers of its own (fiber.h): handing over is a switch of stacks. Each of the program's threads has its fiber, as the ARM9's have
// host threads: when the program returns from an exception into another thread's stack, that thread's fiber goes on.
//
// What isn't C: an exception's entry and return, and the instructions of other modes (mrs, msr), one at a time by the emulator's
// interpreter; the BIOS's few instructions around an interrupt (bios.cpp). Code that isn't recompiled would run there too: each such
// address is logged ("[recomp7] not recompiled"), for the next build to take in.
#if defined(DS_RECOMP) && defined(DS_RECOMP7)
#include "ds.h"
#include "fiber.h"
#include "cpu7.h"  // (the generated code's, with the ARM7's names)

#include <algorithm>
#include <map>
#include <cstdlib>
#include <vector>

extern "C" {
extern const GuestEntry guest_entries[];  // (guest7_entries)
extern const u32 guest_entry_count;
u8 **ds_pt;  // (ds7_pt)
int rt_ticks;
volatile u32 rt_preempt_flag;
}

namespace ds {

static Ds *D;
static CPU rc;              // the running thread's registers
static const int SLICE = 64;
static const int CYCLES = 2;  // system cycles a tick: the ARM7 runs at half the system clock (as the interpreter counts: 32 for 16 instructions)

// ---------------------------------------------------------------- memory, registers
extern "C" u32 ds_rd_slow(u32 a, int size) {
    Cpu &c = D->c7;
    return size == 1 ? rd8_io(c, a) : size == 2 ? rd16_io(c, a) : rd32_io(c, a);
}
extern "C" void ds_wr_slow(u32 a, u32 v, int size) {
    Cpu &c = D->c7;
    if (size == 1) wr8_io(c, a, (u8)v);
    else if (size == 2) wr16_io(c, a, (u16)v);
    else wr32_io(c, a, v);
}

static void to_c7(u32 pc) {
    Cpu &c = D->c7;
    memcpy(c.r, rc.r, 15 * 4);
    c.r[15] = pc & ~1u;
    c.cpsr = (c.cpsr & 0x07ffffdfu) | (rc.nf & 1) << 31 | (rc.zf & 1) << 30 | (rc.cf & 1) << 29 | (rc.vf & 1) << 28 | (rc.qf & 1) << 27 |
             (pc & 1) << 5;
}
static void from_c7() {
    const Cpu &c = D->c7;
    memcpy(rc.r, c.r, 15 * 4);
    rc.nf = c.cpsr >> 31;
    rc.zf = (c.cpsr >> 30) & 1;
    rc.cf = (c.cpsr >> 29) & 1;
    rc.vf = (c.cpsr >> 28) & 1;
    rc.qf = (c.cpsr >> 27) & 1;
    rc.pc = c.r[15] | ((c.cpsr >> 5) & 1);
}
static u32 sys_sp() {
    const Cpu &c = D->c7;
    const u32 m = c.cpsr & 0x1f;
    return m == M_SYS || m == M_USR ? c.r[13] : c.bank13[0];
}

static const GuestEntry *lookup(u32 a) {
    static struct { u32 a; const GuestEntry *e; } cache[1024];
    auto &k = cache[(a >> 1) & 1023];
    if (k.a == a && k.e) return k.e;
    u32 lo = 0, hi = guest_entry_count;
    while (lo < hi) {
        const u32 mid = (lo + hi) / 2;
        if (guest_entries[mid].addr < a) lo = mid + 1;
        else hi = mid;
    }
    const GuestEntry *e = lo < guest_entry_count && guest_entries[lo].addr == a ? &guest_entries[lo] : nullptr;
    if (e) k.a = a, k.e = e;
    return e;
}

// ---------------------------------------------------------------- the threads' fibers, and handing back to the ARM9's time
struct Thread7 {
    Fib *f;
    u32 key;  // waiting: its system stack pointer when the program left it
    bool waiting;
    int irq_depth;  // a handler running as C (deliver_irq), and whether the interrupt has already returned in it (recomp.cpp)
    bool irq_back;
};
static std::vector<Thread7 *> threads;
static Thread7 *cur;  // the one that runs, or ran last
static Fib *host;     // the ARM9's side, which handed the cycles over
static int switches;
static u64 steps;  // instructions the interpreter ran

static void yield() { fib_switch(cur->f, host); }

// cycles spent: handed back once the slice given is
static inline void spend(int n) {
    Cpu &c = D->c7;
    c.budget -= n;
    c.cycles += n;
    if (c.budget <= 0) yield();
}

static bool irq_ready() {
    const Cpu &c = D->c7;
    return c.ime && irq_pending(c) && !(c.cpsr & 0x80);
}
static void wait_halt() {
    Cpu &c = D->c7;
    while (!irq_pending(c)) {
        c.cycles += c.budget > 0 ? c.budget : 0;
        c.budget = 0;
        yield();
    }
    c.halted = false;
}

// DS_INTERP_HIST=1: the addresses the interpreter ran most, with the report every 300 frames (what is left to make C)
static bool hist_on = getenv("DS_INTERP_HIST") != nullptr;
static std::map<u32, u64> hist;
void dump_hist_7() {
    std::vector<std::pair<u64, u32>> v;
    for (auto &k : hist) v.push_back({k.second, k.first});
    std::sort(v.rbegin(), v.rend());
    for (size_t i = 0; i < v.size() && i < 60; i++) log("[hist7] %08x %llu\n", v[i].second, (unsigned long long)v[i].first);
    hist.clear();
}
static void interp(u32 stop, u32 stop_sp, u32 stop_mode, bool leave = false);

static void maybe_switch(u32 before);
static u64 hle_irqs;

// An interrupt, taken where the program goes on (rc: its registers). The BIOS's part (bios.cpp's irq7: stmfd sp!, {r0-r3, r12, lr};
// r0 = 0x04000000; a call to the handler at 0x03FFFFFC; ldmfd sp!, {r0-r3, r12, lr}; subs pc, lr, #4) is done here, the handler run
// as C. Its return may load another thread's registers (the OS's switch, on the interrupt's stack): the system mode's stack pointer
// then isn't the one left, and that thread's fiber goes on (maybe_switch), this one when it's switched back to.
static void deliver_irq(u32 resume, bool can_leave = false) {
    to_c7(resume);
    Cpu &c = D->c7;
    const u32 mode = c.cpsr & 0x1f;
    take_irq(c);
    const u32 h = rd32(c, 0x03fffffc);
    const GuestEntry *e = lookup(h);
    if (!e) {  // (a handler that isn't C: the BIOS's code, by the interpreter)
        static int n;
        if (n++ < 8) log("[recomp7] an interrupt handler not recompiled: %08x\n", h);
        interp(resume, 0, mode);
        return;
    }
    hle_irqs++;
    u32 sp = c.r[13] - 24;
    const u32 saved[6] = {c.r[0], c.r[1], c.r[2], c.r[3], c.r[12], c.r[14]};
    for (int i = 0; i < 6; i++) wr32(c, sp + 4 * i, saved[i]);
    c.r[13] = sp;
    c.r[0] = 0x04000000;
    c.r[14] = 0x30;  // (the BIOS's ldmfd, after its call)
    c.r[15] = h & ~1u;
    c.cpsr = (c.cpsr & ~0x20u) | (h & 1) << 5;
    from_c7();
    cur->irq_depth++;
    const bool back_before = cur->irq_back;
    cur->irq_back = false;
    e->fn(&rc, e->entry);
    // (a handler can call through a register with its own return address, `ldr lr, =x ; bx r0`: the function returns to x, code of
    // its own, and the C comes back here with it to run)
    // (The handler's end may have done the return itself: the OS's switch, `subs pc, lr` or an ldm with the state, by the
    // interpreter. The processor isn't in the interrupt's mode then, and this thread's own registers are back when it comes here:
    // it goes on where it was.)
    for (int k = 0; (rc.pc & ~1u) != 0x30 && (D->c7.cpsr & 0x1f) == M_IRQ && !cur->irq_back && k < 64; k++) rt_dispatch(&rc, 0);
    cur->irq_depth--;
    cur->irq_back = back_before;
    if ((D->c7.cpsr & 0x1f) != M_IRQ) {
        if (!can_leave && (rc.pc != resume || (D->c7.cpsr & 0x1f) != mode)) {
            to_c7(rc.pc);
            interp(resume, 0, mode);
        }
        return;
    }
    to_c7(rc.pc);
    if ((rc.pc & ~1u) != 0x30) {
        static int n;
        if (n++ < 8) log("[recomp7] an interrupt handler came back at %08x, not to the BIOS\n", rc.pc);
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
    from_c7();
}

static void thread_main(void *arg);
static Thread7 *new_thread() {
    Thread7 *t = new Thread7{nullptr, sys_sp(), false, 0, false};
    t->f = fib_new(thread_main, t, 1 << 20);
    threads.push_back(t);
    return t;
}

static void maybe_switch(u32 before) {
    const u32 sp = sys_sp();
    if (sp == before) return;
    cur->key = before;
    Thread7 *to = nullptr;
    for (Thread7 *t : threads)
        if (t != cur && t->waiting && t->key == sp) {
            to = t;
            break;
        }
    if (!to) {
        to = new_thread();
        if (threads.size() < 20) log("[recomp7] a new thread at %08x (sp %08x): %d fibers\n", D->c7.r[15], sp, (int)threads.size());
    }
    Thread7 *me = cur;
    me->waiting = true;
    to->waiting = false;
    switches++;
    cur = to;
    fib_switch(me->f, to->f);
    cur = me;
    me->waiting = false;
}

// the interpreter, from c7's state (as recomp.cpp's)
static void interp(u32 stop, u32 stop_sp, u32 stop_mode, bool leave) {
    Cpu &c = D->c7;
    bool loaded = false;
    for (bool first = true;; first = false) {
        const u32 T = (c.cpsr >> 5) & 1;
        const u32 pc = c.r[15] | T;
        if (loaded && lookup(pc)) break;
        if (!first && pc == stop && (!stop_mode || (c.cpsr & 0x1f) == stop_mode) && (!stop_sp || c.r[13] >= stop_sp)) break;
        if (c.halted) wait_halt();
        if (irq_ready()) {  // (the BIOS's part and the handler as C here too: deliver_irq, back where it was)
            from_c7();
            deliver_irq(pc);
            continue;
        }
        const u32 mode = c.cpsr & 0x1f;
        cpu_step(c);
        steps++;
        if (hist_on) hist[pc]++;
        if (--rt_ticks < 0) {
            rt_ticks += SLICE;
            spend(SLICE * CYCLES);
        }
        const u32 now = c.cpsr & 0x1f;
        if (now != mode && (now == M_SYS || now == M_USR) && mode != M_SYS && mode != M_USR) {
            if (cur->irq_depth) cur->irq_back = true;
            maybe_switch(c.left_sp);
            if (leave) loaded = true;
        }
        const u32 next = (pc & ~1u) + (T ? 2 : 4);
        if (c.r[15] != next && c.r[14] == (next | T)) {
            const u32 to = c.r[15] | ((c.cpsr >> 5) & 1);
            if (const GuestEntry *e = lookup(to)) {
                from_c7();
                e->fn(&rc, e->entry);
                to_c7(rc.pc);
            }
        }
    }
    from_c7();
}

// ---------------------------------------------------------------- what the generated code calls
static std::vector<u32> told;  // (addresses run in the interpreter that the game's own code holds, each logged once)
extern "C" void rt_dispatch(CPU *c, u32) {
    if (cur->irq_back) return;  // (the interrupt returned in its handler: back to deliver_irq)
    if (const GuestEntry *e = lookup(c->pc)) {
        e->fn(c, e->entry);
        return;
    }
    const u32 a = c->pc & ~1u;
    if (a >= 0x02000000 && told.size() < 64 && std::find(told.begin(), told.end(), c->pc) == told.end()) {
        told.push_back(c->pc);
        log("[recomp7] not recompiled: %08x (lr %08x)\n", c->pc, c->r[14]);
    }
    to_c7(c->pc);
    interp(c->r[14], c->r[13], D->c7.cpsr & 0x1f);
}

extern "C" void rt_preempt(CPU *c) {
    rt_ticks += SLICE;
    spend(SLICE * CYCLES);
    if (D->c7.halted) wait_halt();
    if (irq_ready()) deliver_irq(c->pc, true);
}

extern "C" void rt_interp1(CPU *, u32 addr, u32 word) {
    to_c7(addr);
    cpu_exec_arm(D->c7, word);
    steps++;
    from_c7();
    if (D->c7.halted) wait_halt();
    if (irq_ready()) deliver_irq(addr + 4, true);  // (the generated code checks pc after this, as after the others)
}

extern "C" void rt_interp_until(CPU *, u32 addr, u32 stop) {
    to_c7(addr);
    interp(stop, 0, 0, true);
}

extern "C" void rt_svc(CPU *c, u32 imm) {
    const u32 n = imm > 0xff ? (imm >> 16) & 0xff : imm;
    const u32 next = c->pc;
    Cpu &k = D->c7;
    for (;;) {
        to_c7(next);
        const s64 before = k.budget;
        const bool done = bios_swi(k, n);
        from_c7();
        if (k.budget < before) {  // time the call takes (WaitByLoop): it waits it out, the rest of the machine going on
            k.cycles += before - k.budget;
            while (k.budget <= 0) yield();
        }
        if (done) break;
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
    static int n;
    if (n++ < 20) log("[recomp7] an undefined instruction %08x at %08x (lr %08x)\n", word, addr, c->r[14]);
}

static void thread_main(void *arg) {
    cur = (Thread7 *)arg;
    from_c7();
    for (;;) rt_dispatch(&rc, 0);
}

// ---------------------------------------------------------------- the ARM9's side
void recomp7_init(Ds &d) {
    D = &d;
    ds_pt = d.c7.pt;
    rt_ticks = SLICE;
    cur = new_thread();
    log("[recomp7] the ARM7 as C: %u recompiled entries\n", guest_entry_count);
}

void arm7_run(Ds &d) {
    Cpu &c = d.c7;
    if (c.halted && !irq_pending(c)) {
        c.cycles += c.budget;
        c.budget = 0;
        return;
    }
    if (c.budget <= 0) return;
    host = fib_self();
    fib_switch(host, cur->f);
}

u64 recomp7_interp_steps() {
    const u64 n = steps;
    steps = 0;
    return n;
}

int recomp7_switches() {
    const int n = switches;
    switches = 0;
    return n;
}

}  // namespace ds
#endif
