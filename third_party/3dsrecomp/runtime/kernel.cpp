// Kernel objects, scheduler and SVCs.
#include "kernel.h"

#ifdef __WIIU__
#include <coreinit/event.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <malloc.h>
#else
#include <dlfcn.h>
#endif
#include <mach/mach.h>
#include <pthread.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <set>

#include "loader.h"
#include "service.h"
#include "services/services.h"
#include "trace.h"

#ifdef __SWITCH__
void switch_guest_thread_started();
#endif

namespace kernel {

std::mutex kmutex;
static std::map<Handle, ObjPtr> handles;
static Handle next_handle = 0x00010001;
static std::vector<std::shared_ptr<Thread>> threads;
// The ones that haven't ended, which is what the scheduler and the arbiters look through. `threads` keeps every thread there has been
// (handles and logs point at them), and game P game P makes two a second: 1677 after 14 minutes, each context switch a walk over
// all of them, and the watchdog's list of them 2 to 3 s with the kernel lock held, the game stopped, every 30 s (Switch, 2026-11-22).
static std::vector<Thread *> live;
static Thread *running = nullptr;
static u64 ready_counter = 1;
static u32 next_thread_id = 1;
static std::set<u32> tls_used;
static u64 boot_ns;
static std::shared_ptr<Process> self_process = std::make_shared<Process>();
static std::shared_ptr<ResLimit> self_reslimit = std::make_shared<ResLimit>();
u32 heap_size, linear_used;

// What the process holds of the application's memory, as the 3DS counts it: its program's pages, its stack and what it has asked for. A
// game may take all that is left at its start for its heap. It was a round 4 MB for the program: one whose program is 2.2 MB got a heap
// 1.8 MB smaller than on a 3DS, ran out of it and stopped with a fatal error before its first picture (2026-12-20).
static u32 memory_used() {
    const auto pages = [](u32 n) { return (n + 0xFFFu) & ~0xFFFu; };
    const u32 program = pages(g_game.text_size) + pages(g_game.ro_size) + pages(g_game.data_size + g_game.bss_size) + pages(g_game.stack_size) + 0x1000;
    return program + heap_size + linear_used;
}
#ifndef __WIIU__
static thread_local Thread *tls_thread;
#endif
static void flush_deferred();
static std::atomic<int> lock_wanted;  // host threads in lock_soon: svc_dispatch lets them go first

bool lock_soon(Lock &lk) {
    static u64 without_since;  // (one host thread calls this, the sound's) since when it has gone without the lock, 0 if it had it last time
    static char holder[64];
    static u32 said;
    lock_wanted++;
    const u64 until = real_ns() + 1000000;
    bool got;
    while (!(got = lk.try_lock()) && real_ns() < until) {
#ifdef __WIIU__
        OSSleepTicks(OSMicrosecondsToTicks(50));
#else
        std::this_thread::sleep_for(std::chrono::microseconds(50));
#endif
    }
    lock_wanted--;
    if (!got && !without_since) {
        without_since = real_ns();
        const Thread *t = running;  // read without the lock, for the log alone: threads are never freed, and a stale answer costs a wrong name
        if (t && t->in_svc >= 0 && t->in_service) snprintf(holder, sizeof holder, "%s command %08x", t->in_service, t->in_cmd);
        else if (t && t->in_svc >= 0) snprintf(holder, sizeof holder, "svc %02x", (unsigned)t->in_svc);
        else snprintf(holder, sizeof holder, "a host thread");
    } else if (got && without_since) {
        if (said++ < 200) LOG("[lock] the kernel lock was held for about %u ms (%s): the sound went on without it\n", (u32)((real_ns() - without_since) / 1000000), holder);
        without_since = 0;
    }
    return got;
}

// ---------------------------------------------------------------- handles
Handle add_handle(ObjPtr o) {
    Handle h = next_handle++;
    handles[h] = std::move(o);
    return h;
}

ObjPtr get_object(Handle h) {
    if (h == CURRENT_THREAD) {
        Thread *t = current_thread();
        return t ? t->shared_from_this() : nullptr;
    }
    if (h == CURRENT_PROCESS) return self_process;
    auto it = handles.find(h);
    return it == handles.end() ? nullptr : it->second;
}

bool close_handle(Handle h) { return handles.erase(h) > 0; }

#ifdef __WIIU__  // no thread-local storage in an RPX
Thread *current_thread() { return (Thread *)OSGetThreadSpecific(OS_THREAD_SPECIFIC_0); }
#else
Thread *current_thread() { return tls_thread; }
#endif

std::shared_ptr<Event> make_event(ResetType rt, const char *name) {
    auto e = std::make_shared<Event>();
    e->reset = rt;
    e->name = name;
    return e;
}

// ---------------------------------------------------------------- time
u64 real_ns() {
    return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// The guest clock (timers, timeouts, the system tick): real time scaled by the game speed, so at any speed the
// game sees as much time pass per VBlank as on the 3DS
static std::mutex clock_m;
static u64 clock_vbase, clock_rbase;  // guest and real time at the last speed change
static u32 clock_pct = 100;

u64 now_ns() {
    std::lock_guard<std::mutex> lk(clock_m);
    const u64 r = real_ns();
    if (!clock_rbase) clock_vbase = clock_rbase = r;
    return clock_vbase + (r - clock_rbase) * clock_pct / 100;
}

static u64 to_real(u64 guest_ns) {
    std::lock_guard<std::mutex> lk(clock_m);
    return guest_ns * 100 / clock_pct;
}


u64 system_tick() {
    u64 ns = now_ns() - boot_ns;
    // 268111856 Hz
#ifdef __WIIU__
    return ns / 1000000000u * 268111856u + ns % 1000000000u * 268111856u / 1000000000u;
#else
    return (u64)((__uint128_t)ns * 268111856u / 1000000000u);
#endif
}

// timeouts run on a host thread
struct TimeoutQueue {
    std::multimap<u64, std::function<void()>> q;
    std::condition_variable cv;
    std::thread th;
};
static TimeoutQueue tq;

#ifdef __WIIU__
// wut's timed condition wait sets a timer, then sleeps. If the timer fires in between, its signal is lost and the thread sleeps until
// something else wakes it, and every guest thread waiting on a timeout stops with it: a loading screen that never ends, while the
// frames driven by VBlank carry on. The system's own event wait has no such gap.
static OSEvent tq_event;
static bool tq_event_ready;
static void tq_wake() {
    if (tq_event_ready) OSSignalEvent(&tq_event);
}
#else
static void tq_wake() { tq.cv.notify_one(); }
#endif

// until a timeout is added, or for this long in real time (0: no limit); the kernel lock is let go meanwhile
static void tq_sleep(Lock &lk, u64 real_ns) {
#ifdef __WIIU__
    lk.unlock();
    if (real_ns) OSWaitEventWithTimeout(&tq_event, real_ns);
    else OSWaitEvent(&tq_event);
    lk.lock();
#else
    if (real_ns) tq.cv.wait_for(lk, std::chrono::nanoseconds(real_ns));
    else tq.cv.wait(lk);
#endif
}

void set_clock_speed(u32 pct) {
    const u64 v = now_ns();
    {
        std::lock_guard<std::mutex> lk(clock_m);
        if (pct == clock_pct || !pct) return;
        clock_vbase = v;
        clock_rbase = real_ns();
        clock_pct = pct;
    }
    tq_wake();  // pending timeouts now fall due at another real time
}

void add_timeout(u64 deadline, std::function<void()> fn) {
    tq.q.emplace(deadline, std::move(fn));
    tq_wake();
}

void timers_poke() { tq_wake(); }

static void timeout_thread() {
    Lock lk(kmutex);
    for (;;) {
        if (tq.q.empty()) {
            tq_sleep(lk, 0);
            continue;
        }
        u64 t = tq.q.begin()->first;
        u64 n = now_ns();
        if (t > n) {
            tq_sleep(lk, std::max<u64>(to_real(t - n), 1));
            continue;
        }
        auto fn = std::move(tq.q.begin()->second);
        tq.q.erase(tq.q.begin());
        fn();
        schedule_async();
    }
}

// ---------------------------------------------------------------- scheduling
static bool better(const Thread *t, const Thread *best) {
    return !best || t->priority < best->priority || (t->priority == best->priority && t->ready_seq < best->ready_seq);
}
static bool resting(const Thread *t) { return t->rest_until && now_ns() < t->rest_until; }  // (turn_over)
static int main_priority() {
    for (const Thread *t : live)
        if (t->id == 1) return t->priority;
    return 48;
}
// (one that rests is the best only when there is no other, neither ready nor, for `cur`, running; one that rests for the main thread's sake
// alone, not restless, goes before those worse than it all the same, and keeps the second core's from passing it, as it does on a 3DS)
static Thread *best_ready(const Thread *cur = nullptr) {
    Thread *best = nullptr, *last = nullptr;
    const Thread *holds = nullptr;
    for (Thread *t : live)
        if (t->core == 1 && t->status == TStatus::Ready && !t->restless && better(t, holds) && resting(t)) holds = t;
    for (Thread *t : live) {
        if (t->status != TStatus::Ready) continue;
        Thread *&of = resting(t) || (holds && t->core == 1 && t != holds && better(holds, t)) ? last : best;
        if (better(t, of)) of = t;
    }
    if (last && !last->restless && (!best || best->priority > main_priority()) && better(last, best) && !(cur && cur->core != 1 && cur->priority <= main_priority())) return last;
    return best || (cur && cur->core != 1) ? best : last;
}

static void make_ready(Thread *t, bool front = false) {
    t->status = TStatus::Ready;
    t->ready_seq = front ? 0 : ready_counter++;
    t->woken = false;
    t->beside_since = 0;
}

// A 3DS has two cores for a game's threads, and only one thread runs at a time here, the one with the best priority. A thread made
// for the second core with the same priority as the game's main thread then had to wait until that one stopped to wait for something,
// where a 3DS runs it at once, beside it. One game's marks what can be seen, looking for new objects every millisecond while the main
// thread makes a whole area's: here it came too late for that frame, which was drawn without them at every change of area (found on
// a PC, counting each frame's draws, 2026-12-16). So such a thread, when what it waited for wakes it, gets the CPU from a thread of
// the first core at its own priority, as a better one does, and keeps it until it waits again, or for a moment (BESIDE_NS) if it
// doesn't: both go on, as on a 3DS. Not one that gives way (a sleep of 0 in a loop): the two would change places at every call.
// On unless the game's render.txt or the player (Second core, on the start screen and in the game's menu) turns it off.
static std::atomic<bool> second_core{true};
constexpr u64 BESIDE_NS = 2000000;
void set_second_core(bool on) { second_core = on; }

static Thread *beside(const Thread *cur) {
    if (!second_core || cur->core == 1) return nullptr;
    for (Thread *t : live)
        if (t->status == TStatus::Ready && t->core == 1 && t->woken && t->priority == cur->priority) return t;
    return nullptr;
}

// The other way round: a thread of the second core with a better priority than the main one that never waits. One game's goes round its
// twenty streams of sound with no rest at all: on a 3DS it only wears the second core out, and here nobody else ran again and the game
// stood still before its first picture (2026-12-26). So one that has hardly waited for anything in half a second is taken for restless: from
// there on it has the CPU for a turn at a time, and after each the first core's threads go before it for a while, whatever their priority.
// With none of them ready it goes on as it likes.
// Until 2026-12-27 20 ms without waiting were enough, and it stayed so for as long as its jobs were longer than a turn. On a console that
// caught the threads that unpack files in two other games, and from then on the threads at the back of the first core, which have all the
// time in the world, went before the one that the main thread was waiting for. So it takes a thread that does nothing else, it is forgotten as
// soon as it rests a fourth of the time, and threads worse than the main one give it most of the time.
constexpr u64 HOG_NS = 500000000;
struct Turns {
    u64 turn, rest;
};
static u64 ms_ns(double ms) { return (u64)(ms * 1000000); }
static Turns turns_with(const Thread *first) {
    return first && first->priority > main_priority() ? Turns{ms_ns(2), ms_ns(0.5)} : Turns{ms_ns(0.5), ms_ns(4)};
}
// And one that does wait, but works long when it works: a game's loader, on the second core with a better priority than the main thread,
// unpacks the next place of its world for 40 ms while the player walks on. On a 3DS the main thread goes on beside it; here it stood still, two or
// three pictures lost with the CPU half idle before and after (the user's console, 2026-12-28). So past its first 2 ms without a wait it
// shares: a third of the time for it, about what a 3DS lets a game have of that core, and the rest for the main thread and those better, as long
// as they have something to do. Not one of a much better priority: more likely the game's sound, which can't come late.
constexpr u64 BURST_NS = 2000000, SHARE_TURN_NS = 1000000, SHARE_REST_NS = 2000000;
constexpr int NEAR_MAIN = 4;
static u64 share_turn(const Thread *t) { return t->burst + SHARE_TURN_NS < BURST_NS ? BURST_NS - t->burst : SHARE_TURN_NS; }
static bool shares_with(const Thread *t, const Thread *first) {
    const int main = main_priority();
    return second_core && first && first->priority <= main && t->priority + NEAR_MAIN >= main;
}
// how much of the time it has waited, since it was last looked at
static void weigh(Thread *t, u64 now) {
    if (!t->since) t->since = now, t->waited = 0;
    const u64 span = now - t->since;
    if (span < HOG_NS) return;
    const bool was = t->restless;
    t->restless = t->waited * (was ? 4 : 20) < span;
    if (t->restless && !was) {
        static int told;
        if (told++ < 5) LOG("[kernel] thread %u, of the second core (priority %d), doesn't wait for anything: it takes turns with the first core's\n", t->id, t->priority);
    }
    t->since = now, t->waited = 0;
}
static Thread *best_of_first() {
    Thread *best = nullptr;
    for (Thread *t : live)
        if (t->status == TStatus::Ready && t->core != 1 && better(t, best)) best = t;
    return best;
}
// schedule_async is called again by then (the timers' thread does after each timer)
static void look_again(u64 at) {
    static u64 set;
    if (set > now_ns() && set <= at) return;
    set = at;
    add_timeout(at, [at] {
        if (set == at) set = 0;
    });
}
// Whether `cur`, which has the CPU, has to leave it to the first core's threads (one of them is ready).
static bool turn_over(Thread *cur) {
    const u64 now = now_ns();
    weigh(cur, now);
    if (!cur->restless) {
        if (!shares_with(cur, best_of_first())) return false;
        if (now < cur->rest_until) return true;
        const u64 turn = share_turn(cur);
        if (now - cur->got < turn) {
            look_again(cur->got + turn);
            return false;
        }
        cur->rest_until = now + SHARE_REST_NS;
        look_again(cur->rest_until);
        static bool told;
        if (!told) LOG("[kernel] thread %u, of the second core (priority %d), shares its long jobs' time with the main thread's from here on\n", cur->id, cur->priority);
        told = true;
        return true;
    }
    const Turns with = turns_with(best_of_first());
    if (now >= cur->rest_until && now - cur->got < with.turn) {
        look_again(cur->got + with.turn);
        return false;
    }
    if (now >= cur->rest_until) cur->rest_until = now + with.rest;
    look_again(cur->rest_until);
    return true;
}
static void has_waited(Thread *t) {
    if (t->core != 1 || !t->waits_since) return;
    const u64 now = now_ns();
    t->waited += now - t->waits_since, t->waits_since = 0;
    t->burst = 0;
    if (!t->restless) t->rest_until = 0;
    weigh(t, now);
}
static void leaves(Thread *cur) {
    if (cur->core == 1) cur->burst += now_ns() - cur->got;
    if (cur->core == 1 && cur->status != TStatus::Ready) cur->waits_since = now_ns();
}

// Gives the CPU to `next` (or to nobody).
static void give_cpu(Thread *next, const Thread *cur = nullptr) {
    if (trace::on.load(std::memory_order_relaxed)) {
        static u32 who;
        static u64 since;
        const u64 t = trace::now();
        if (who) {
            const Thread *was = cur ? cur : running;
            trace::add(trace::GUEST, who, !was ? 0 : was->status == TStatus::Ready ? 1 : was->status == TStatus::WaitSync ? 2 : was->status == TStatus::WaitSleep ? 3 : 4, since, t);
        }
        who = next ? next->id : 0, since = t;
        if (next) next->given = t;
    }
    running = next;
    if (!next) return;
    next->status = TStatus::Running;
    if (next->core == 1) {
        next->got = now_ns();
        if (const Thread *first = best_of_first()) {
            if (next->restless) look_again(next->got + turns_with(first).turn);
            else if (shares_with(next, first)) look_again(next->got + share_turn(next));
        }
    }
    if (next != cur) next->cv.notify_one();
}

// Gives the CPU to the best ready thread (or to `next`) and, if that is not `cur`, waits until `cur` runs again.
static void switch_from(Thread *cur, Lock &lk, Thread *next = nullptr) {
    flush_deferred();
    leaves(cur);
    if (!next) next = best_ready();
    cur->beside_since = 0;
    give_cpu(next, cur);
    if (next == cur) return;
    kstats.switches++;
    cur->cv.wait(lk, [&] { return running == cur; });
    if (cur->given && trace::on.load(std::memory_order_relaxed))
        if (const u64 t = trace::now(); t - cur->given > 150000) trace::add(trace::WAKE, cur->id, 0, cur->given, t);
}

void resume_thread(Thread *t) {
    if (t->status == TStatus::Dead || t->status == TStatus::Ready || t->status == TStatus::Running) return;
    for (auto &o : t->wait_objs) o->remove_waiter(t);
    t->wait_objs.clear();
    t->wait_gen++;
    has_waited(t);
    make_ready(t);
    t->woken = true;
}

// Host-side updates of guest shared memory that guest code modifies with read-modify-write sequences (e.g. the
// GSP interrupt queue) must not interleave with guest code. Only the `running` thread executes guest code, and
// while the kernel lock is held it can only be doing so outside an SVC: such updates are deferred until it
// enters its next SVC (or blocks).
static std::vector<std::function<void()>> deferred_work;

void run_when_quiescent(std::function<void()> fn) {
    if (!running) fn();
    else {
        deferred_work.push_back(std::move(fn));
        rt_preempt_flag = 1;  // (a guest loop may be polling what fn updates)
    }
}

static void flush_deferred() {
    while (!deferred_work.empty()) {
        auto d = std::move(deferred_work);
        deferred_work.clear();
        for (auto &f : d) f();
    }
}

void schedule_async() {
    if (running) {
        // the running thread keeps the CPU until its next SVC unless it is told to give way
        Thread *best = best_ready(running);
        if (best && best->priority < running->priority) rt_preempt_flag = 1;
        else if (running->core == 1 && best_of_first() && turn_over(running)) rt_preempt_flag = 1;
        else if (beside(running)) rt_preempt_flag = 1;
        else if (best && running->beside_since && best->priority == running->priority && real_ns() - running->beside_since > BESIDE_NS) rt_preempt_flag = 1;
        return;
    }
    flush_deferred();
    Thread *next = best_ready();
    if (!next) return;
    kstats.wakes++;
    give_cpu(next);
}

void reschedule(Lock &lk) {
    Thread *cur = current_thread();
    Thread *best = best_ready(cur);
    if (!best) return;
    if (cur->core == 1 && best_of_first() && turn_over(cur)) {
        make_ready(cur);
        switch_from(cur, lk);  // (cur rests now, so it goes to another; chosen there, after the updates put off, which may wake a better one)
        return;
    }
    if (best->priority >= cur->priority) {
        if (Thread *t = beside(cur)) {
            static bool told;
            if (!told) LOG("[kernel] thread %u, of the second core, runs beside thread %u from here on (priority %d)\n", t->id, cur->id, t->priority);
            told = true;
            make_ready(cur, true);
            t->beside_since = real_ns();
            switch_from(cur, lk, t);
        } else if (cur->beside_since && best->priority == cur->priority && real_ns() - cur->beside_since > BESIDE_NS) {
            make_ready(cur);
            switch_from(cur, lk);
        }
        return;
    }
    const bool was_beside = cur->beside_since;
    make_ready(cur, true);
    cur->woken = was_beside;  // (beside again once the better one is done)
    switch_from(cur, lk);
}

void block_current(Lock &lk) {
    Thread *cur = current_thread();
    switch_from(cur, lk);
}

static void yield_current(Lock &lk) {
    Thread *cur = current_thread();
    make_ready(cur);
    switch_from(cur, lk);
}

void sleep_current(u64 ns, Lock &lk) {
    Thread *t = current_thread();
    t->status = TStatus::WaitSleep;
    u64 gen = t->wait_gen;
    add_timeout(now_ns() + ns, [t, gen] {
        if (t->wait_gen == gen && t->status == TStatus::WaitSleep) resume_thread(t);
    });
    block_current(lk);
}

// Storage is what this is for. A read used to keep the CPU: every other thread of the game, its sound thread among them, stood still for as
// long as the storage took, which on a console is most of a transition between scenes, and the sound stuttered through each one (2026-11-10).
// (and the process ending: stop_for_exit. A thread of the game was reading a file here when the frontend's _exit unmounted the card under
// it, a data abort in the C library's lseek that the console reported as an error on closing: crash report, 2026-12-05)
static std::atomic<bool> g_exiting{false};
static std::atomic<int> g_blocked_work{0};
static void park_for_exit() {
    for (;;) std::this_thread::sleep_for(std::chrono::seconds(3600));
}
bool stop_for_exit(int wait_ms) {
    g_exiting = true;
    bool locked = false;
    for (int i = 0; i < wait_ms; i++) {
        if (!locked) locked = kmutex.try_lock();  // (kept: nothing of the game's runs under it from here on)
        if (locked && !g_blocked_work) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}
// the lock stop_for_exit kept, let go: each thread of the game that gets it parks (parked_here), where the frontend can end it
// One that only computes asks the kernel for nothing: the flag its loops look at brings it here too (one was still running after 3 s, and
// the game ended at HOME instead of the list). It stays up: rt_preempt parks before it would lower it.
void let_go_for_exit() {
    rt_preempt_flag = 1;
    kmutex.unlock();
}
static void parked_here(Lock &lk) {
    if (!g_exiting.load(std::memory_order_relaxed)) return;
    lk.unlock();
    park_for_exit();
}
void run_blocked(Lock &lk, const std::function<void()> &work) {
    Thread *cur = current_thread();
    cur->status = TStatus::WaitSleep;  // with no timeout set: nothing resumes it but the end of this
    cur->wait_gen++;
    flush_deferred();
    leaves(cur);
    give_cpu(best_ready());
    lk.unlock();
    g_blocked_work++;
    if (g_exiting) {
        g_blocked_work--;
        park_for_exit();
    }
    work();
    g_blocked_work--;
    if (g_exiting) park_for_exit();
    lk.lock();
    has_waited(cur);
    make_ready(cur, true);
    schedule_async();  // takes the CPU if it's free, and asks a thread of lower priority for it otherwise
    cur->cv.wait(lk, [&] { return running == cur; });
}

// ---------------------------------------------------------------- wait objects
void WaitObject::add_waiter(Thread *t) {
    if (std::find(waiters.begin(), waiters.end(), t) == waiters.end()) waiters.push_back(t);
}

void WaitObject::remove_waiter(Thread *t) { waiters.erase(std::remove(waiters.begin(), waiters.end(), t), waiters.end()); }

void WaitObject::wakeup_waiters() {
    for (;;) {
        Thread *cand = nullptr;
        for (Thread *t : waiters) {
            if (t->status != TStatus::WaitSync) continue;
            bool ok;
            if (t->wait_all) {
                ok = true;
                for (auto &o : t->wait_objs)
                    if (o->should_wait(t)) ok = false;
            } else {
                ok = !should_wait(t);
            }
            if (ok && (!cand || t->priority < cand->priority)) cand = t;
        }
        if (!cand) break;
        if (cand->wait_all) {
            for (auto &o : cand->wait_objs) o->acquire(cand);
            cand->wait_index = 0;
        } else {
            acquire(cand);
            for (size_t i = 0; i < cand->wait_objs.size(); i++)
                if (cand->wait_objs[i].get() == this) cand->wait_index = (s32)i;
        }
        cand->wait_result = RES_OK;
        resume_thread(cand);
    }
    after_wakeups();
}

void Event::signal() {
    signaled = true;
    wakeup_waiters();
}

void Mutex::acquire(Thread *t) {
    owner = t;
    lock_count++;
}

u32 Mutex::release(Thread *t) {
    if (owner != t) return 0xD8E0041F;  // not owner
    if (--lock_count == 0) {
        owner = nullptr;
        wakeup_waiters();
    }
    return RES_OK;
}

static void timer_schedule(std::shared_ptr<Timer> tm, s64 delay) {
    u64 gen = tm->generation;
    add_timeout(now_ns() + (u64)std::max<s64>(delay, 0), [tm, gen] {
        if (tm->generation != gen) return;
        tm->fire();
        if (tm->interval > 0) timer_schedule(tm, tm->interval);
    });
}

void Timer::fire() {
    signaled = true;
    wakeup_waiters();
}

// ---------------------------------------------------------------- threads
static u32 alloc_tls() {
    for (u32 i = 0;; i++)
        if (!tls_used.count(i)) {
            tls_used.insert(i);
            u32 a = mem::TLS_BASE + i * mem::TLS_SLOT;
            memset(gptr(a), 0, mem::TLS_SLOT);
            return a;
        }
}

static void thread_exit_locked(Thread *t, Lock &lk);

#ifdef __WIIU__
static OSThread *guest_hosts[64];
void *guest_host_thread(u32 i) { return i < 64 ? guest_hosts[i] : nullptr; }
#endif

static void *thread_main(void *arg) {
    Thread *t = (Thread *)arg;
#ifdef __WIIU__
    OSSetThreadSpecific(OS_THREAD_SPECIFIC_0, t);
    guest_hosts[t->id % 64] = OSGetCurrentThread();
#else
    tls_thread = t;
#endif
#ifdef __SWITCH__
    switch_guest_thread_started();  // port/switch/frontend_switch.cpp: guest code on core 1
#endif
    {
        Lock lk(kmutex);
        t->cv.wait(lk, [&] { return running == t; });
    }
    run_guest(&t->cpu);
    Lock lk(kmutex);
    thread_exit_locked(t, lk);
    return nullptr;
}

#ifdef __WIIU__
// Pinned from birth. Asking from inside a pthread, with OSSetThreadAffinity, left guest code on cores 0 and 2 of a real console and core 1 idle (cos coretrace), though Cemu did as it was told.
// Core 1 has the 2 MB of L2, and the GPU thread needs core 2 to itself.
struct GuestHost {
    OSThread os;
    alignas(16) u8 stack[2 << 20];
};
static char guest_names[64][12];

static int guest_entry(int, void *t) {
    thread_main(t);
    return 0;
}

static void start_guest_host(Thread *t) {
    auto *host = (GuestHost *)mem::host_alloc(16, sizeof(GuestHost));
    if (!host) FATAL("no memory for a guest thread\n");
    if (!OSCreateThread(&host->os, guest_entry, 0, t, host->stack + sizeof host->stack, sizeof host->stack, 16, (OSThreadAttributes)(OS_THREAD_ATTRIB_AFFINITY_CPU1 | OS_THREAD_ATTRIB_DETACHED)))
        FATAL("cannot create a guest thread\n");
    char *name = guest_names[t->id % 64];
    snprintf(name, sizeof guest_names[0], "guest %u", t->id);
    OSSetThreadName(&host->os, name);
    OSSetThreadDeallocator(&host->os, [](OSThread *th, void *) { mem::host_free(th); });
    OSSetThreadRunQuantum(&host->os, 1000);  // as wut's pthreads have
    OSResumeThread(&host->os);
}
#endif

std::shared_ptr<Thread> create_thread(u32 entry, u32 arg, u32 stack_top, s32 prio, bool start, s32 core) {
    auto t = std::make_shared<Thread>();
    t->core = core == 1 ? 1 : 0;
    t->id = next_thread_id++;
    t->name = "thread " + std::to_string(t->id);  // (what a thread waiting for it shows in the log's thread list)
    t->priority = prio;
    t->entry = entry;
    t->tls = alloc_tls();
    t->cpu.r[0] = arg;
    t->cpu.r[13] = stack_top & ~7u;
    t->cpu.r[14] = EXIT_MAGIC;
    t->cpu.pc = entry;
    t->cpu.tls = t->tls;
    t->cpu.fpscr = 0x03C00000;  // RunFast: default NaN, flush to zero (what the SDK sets)
    t->cpu.thread = t.get();
    threads.push_back(t);
    live.push_back(t.get());
#ifdef __WIIU__
    start_guest_host(t.get());
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
#ifdef __SWITCH__
    pthread_attr_setstacksize(&attr, 8 << 20);  // from the heap, not reserved address space: 64 MB a thread would add up
#elif defined(_WIN32)
    pthread_attr_setstacksize(&attr, 8 << 20);  // (all of it counts against the memory the system promises, used or not)
#else
    pthread_attr_setstacksize(&attr, 64 << 20);
#endif
    pthread_t pt;
    if (pthread_create(&pt, &attr, thread_main, t.get())) FATAL("pthread_create failed\n");
    t->mach = pthread_mach_thread_np(pt);
    pthread_detach(pt);
#endif
    if (start) make_ready(t.get());
    return t;
}

static void thread_exit_locked(Thread *t, Lock &lk) {
    t->status = TStatus::Dead;
    live.erase(std::remove(live.begin(), live.end(), t), live.end());
#ifdef __WIIU__
    guest_hosts[t->id % 64] = nullptr;
#endif
    tls_used.erase((t->tls - mem::TLS_BASE) / mem::TLS_SLOT);
    t->wakeup_waiters();
    // release mutexes it holds
    for (auto &kv : handles)
        if (auto m = std::dynamic_pointer_cast<Mutex>(kv.second))
            if (m->owner == t) {
                m->lock_count = 1;
                m->release(t);
            }
    give_cpu(best_ready());
    lk.unlock();
    pthread_exit(nullptr);
}

// ---------------------------------------------------------------- memory bookkeeping
struct Region {
    u32 base, size, perm, state;
};
static std::map<u32, Region> regions;  // by base

static void add_region(u32 base, u32 size, u32 perm, u32 state) { regions[base] = {base, size, perm, state}; }

static void remove_region(u32 base, u32 size) {
    // (only exact or splitting removal at region granularity)
    for (auto it = regions.begin(); it != regions.end();) {
        Region r = it->second;
        u32 rend = r.base + r.size, end = base + size;
        if (rend <= base || r.base >= end) {
            ++it;
            continue;
        }
        it = regions.erase(it);
        if (r.base < base) regions[r.base] = {r.base, base - r.base, r.perm, r.state};
        if (rend > end) regions[end] = {end, rend - end, r.perm, r.state};
    }
}

static const Region *find_region(u32 a) {
    auto it = regions.upper_bound(a);
    if (it == regions.begin()) return nullptr;
    --it;
    if (a < it->second.base + it->second.size) return &it->second;
    return nullptr;
}

bool guest_busy() {
    Lock lk(kmutex);
    return running != nullptr;
}

static bool guest_permitted(u32 a, u32 size, u32 permission) {
    const u64 end = (u64)a + size;
    if (!size || end > 0x100000000ull || mem::lent(a, size)) return false;
    const u64 program_end = (u64)g_game.data_addr + g_game.data_size + g_game.bss_size;
    const u32 program_start = permission == 1 ? g_game.text_addr : g_game.data_addr;
    u64 pos = a;
    while (pos < end) {
        if (pos >= program_start && pos < program_end) {
            pos = std::min(end, program_end);
        } else {
            const Region *r = find_region((u32)pos);
            if (!r || !(r->perm & permission)) return false;
            pos = std::min(end, (u64)r->base + r->size);
        }
    }
    return true;
}

bool guest_readable_locked(u32 a, u32 size) {
    return guest_permitted(a, size, 1);
}

bool guest_readable(u32 a, u32 size) {
    if (size && a >= g_game.text_addr && (u64)a + size <= (u64)g_game.data_addr + g_game.data_size + g_game.bss_size &&
        !mem::lent(a, size)) return true;
    Lock lk(kmutex);
    return guest_readable_locked(a, size);
}

bool guest_writable(u32 a, u32 size) {
    return guest_permitted(a, size, 2);
}

std::vector<std::pair<u32, u32>> writable_ranges() {
    std::vector<std::pair<u32, u32>> out;
    const u32 data_end = (g_game.data_addr + g_game.data_size + g_game.bss_size + 0xFFF) & ~0xFFFu;
    out.push_back({g_game.data_addr, data_end});
    Lock lk(kmutex);
    for (auto &[base, r] : regions) {
        if (!(r.perm & 2) || base >= 0x20000000u || (base < data_end && base + r.size > g_game.text_addr)) continue;
        out.push_back({base, base + r.size});
    }
    lk.unlock();
    std::sort(out.begin(), out.end());
    size_t n = 0;
    for (size_t i = 1; i < out.size(); i++) {
        if (out[i].first <= out[n].second) out[n].second = std::max(out[n].second, out[i].second);
        else out[++n] = out[i];
    }
    out.resize(n + 1);
    return out;
}

// linear heap allocator: first fit over free ranges
static std::map<u32, u32> linear_free;  // base -> size
static u32 game_linear;  // linear memory the game itself has asked for (linear_used counts what this runtime takes for it too)

static u32 linear_alloc(u32 size) {
    for (auto it = linear_free.begin(); it != linear_free.end(); ++it) {
        if (it->second >= size) {
            u32 a = it->first, s = it->second;
            linear_free.erase(it);
            if (s > size) linear_free[a + size] = s - size;
            linear_used += size;
            return a;
        }
    }
    return 0;
}

u32 alloc_linear(u32 size) {
    const u32 a = linear_alloc((size + 0xFFF) & ~0xFFFu);
    if (!a) LOG("[kernel] no %u KB of linear memory: %u KB in use, %u KB of them the game's, whose memory is %u KB\n", size >> 10, linear_used >> 10, game_linear >> 10, g_game.app_memory >> 10);
    return a;
}

static bool linear_free_range(u32 a, u32 size) {
    // What is free already stays as it is: a game that gives back nothing (0 bytes) at the end of its memory left the whole free block there
    // with that size, and there was no place for the shared font.
    if (auto it = linear_free.upper_bound(a); (it != linear_free.end() && it->first < a + size) ||
                                              (it != linear_free.begin() && std::prev(it)->first + std::prev(it)->second > a)) {
        LOG("[svc] ControlMemory: %u KB at %08x given back that were free already\n", size >> 10, a);
        return false;
    }
    linear_free[a] = size;
    linear_used -= size;
    // merge neighbours
    auto it = linear_free.find(a);
    if (it != linear_free.begin()) {
        auto p = std::prev(it);
        if (p->first + p->second == it->first) {
            p->second += it->second;
            linear_free.erase(it);
            it = p;
        }
    }
    auto n = std::next(it);
    if (n != linear_free.end() && it->first + it->second == n->first) {
        it->second += n->second;
        linear_free.erase(n);
    }
    return true;
}

// ---------------------------------------------------------------- SVCs
static void wait_on(Thread *t, std::vector<std::shared_ptr<WaitObject>> objs, bool all, s64 timeout, Lock &lk,
                    CPU *c, bool out_index) {
    t->wait_objs = objs;
    t->wait_all = all;
    t->status = TStatus::WaitSync;
    t->wait_result = RES_TIMEOUT;
    t->wait_index = -1;
    for (auto &o : objs) o->add_waiter(t);
    if (timeout >= 0) {
        u64 gen = t->wait_gen;
        add_timeout(now_ns() + (u64)timeout, [t, gen] {
            if (t->wait_gen != gen || t->status != TStatus::WaitSync) return;
            t->wait_result = RES_TIMEOUT;
            t->wait_index = -1;
            resume_thread(t);
        });
    }
    block_current(lk);
    c->r[0] = t->wait_result;
    if (out_index) c->r[1] = (u32)t->wait_index;
}

static u32 svc_control_memory(CPU *c) {
    u32 op = c->r[0], addr0 = c->r[1], addr1 = c->r[2], size = c->r[3], perm = c->r[4];
    u32 kind = op & 0xFF;
    bool linear = op & 0x10000;
    size = (size + 0xFFF) & ~0xFFFu;
    VLOG("[svc] ControlMemory op=%x addr0=%08x addr1=%08x size=%x perm=%x\n", op, addr0, addr1, size, perm);
    switch (kind) {
    case 3: {  // COMMIT
        u32 a;
        if (linear) {
            // No more than the application's memory, as on a 3DS: there is more here, and a game that asks until it is refused took all of it,
            // with no place left for the shared font (2026-12-27).
            if ((u64)game_linear + size > g_game.app_memory) {
                static int told;
                if (told++ < 4) LOG("[svc] ControlMemory: %u KB more of linear memory, past the application's %u KB: refused\n", size >> 10, g_game.app_memory >> 10);
                return RES_OUT_OF_MEMORY;
            }
            a = linear_alloc(size);
            if (!a) return RES_OUT_OF_MEMORY;
            game_linear += size;
        } else {
            a = addr0;
            // a game in a larger memory mode (loader.cpp) can commit past the standard 64 MB heap
            const u32 heap_end = mem::HEAP_BASE + std::max(0x04000000u, g_game.app_memory);
            if (a < mem::HEAP_BASE || a > heap_end || size > heap_end - a) {
                LOG("[svc] ControlMemory: bad heap address %08x\n", a);
                return RES_INVALID_ADDRESS;
            }
            heap_size += size;
        }
        memset(gptr(a), 0, size);
        add_region(a, size, perm, linear ? 5 : 5);
        c->r[1] = a;
        return RES_OK;
    }
    case 1: {  // FREE
        c->r[1] = addr0;
        if (!size) return RES_OK;
        if (addr0 >= mem::LINEAR_BASE && addr0 < mem::LINEAR_BASE + mem::LINEAR_SIZE) {
            if (linear_free_range(addr0, size)) game_linear -= std::min(game_linear, size);
        }
        else heap_size -= std::min(heap_size, size);
        remove_region(addr0, size);
        c->r[1] = addr0;
        return RES_OK;
    }
    case 4: {  // MAP addr1 -> addr0 (alias)
        if (mem::lent(addr0, size)) return RES_INVALID_ADDRESS;  // below the heap: a 3DS maps nothing there either
        LOG("[svc] ControlMemory MAP %08x -> %08x size %x (copying, no alias)\n", addr1, addr0, size);
        memmove(gptr(addr0), gptr(addr1), size);
        add_region(addr0, size, perm, 6);
        c->r[1] = addr0;
        return RES_OK;
    }
    case 5:  // UNMAP addr0, mapped from addr1
        // MAP copied rather than aliased: what the game wrote through the alias (a thread's stack, mostly) goes back to the memory it
        // came from, as if both had been the same pages (writes through both at once still differ)
        if (addr1 && addr1 != addr0 && find_region(addr0) && find_region(addr1) && !mem::lent(addr1, size))
            memmove(gptr(addr1), gptr(addr0), size);
        LOG("[svc] ControlMemory UNMAP %08x (from %08x) size %x\n", addr0, addr1, size);
        remove_region(addr0, size);
        return RES_OK;
    case 6:
        return RES_OK;
    }
    LOG("[svc] ControlMemory: unknown op %x\n", op);
    return 0xE0E01BEE;
}

static u32 svc_query_memory(CPU *c) {
    u32 a = c->r[2];
    const Region *r = find_region(a);
    if (r) {
        c->r[1] = r->base;
        c->r[2] = r->size;
        c->r[3] = r->perm;
        c->r[4] = r->state;
    } else {
        // free gap: up to the next region
        auto it = regions.upper_bound(a);
        u32 base = a & ~0xFFFu;
        u32 end = it == regions.end() ? 0x40000000u : it->first;
        c->r[1] = base;
        c->r[2] = end - base;
        c->r[3] = 0;
        c->r[4] = 0;
    }
    c->r[5] = 0;
    return RES_OK;
}

static u32 svc_arbitrate(CPU *c, Lock &lk) {
    Handle h = c->r[0];
    u32 addr = c->r[1], type = c->r[2];
    s32 value = (s32)c->r[3];
    s64 ns = (s64)((u64)c->r[4] | ((u64)c->r[5] << 32));
    auto arb = get<Arbiter>(h);
    if (!arb) return RES_INVALID_HANDLE;
    Thread *t = current_thread();
    switch (type) {
    case 0: {  // signal
        std::vector<Thread *> ws;
        for (Thread *th : live)
            if (th->status == TStatus::WaitArb && th->arb == arb.get() && th->arb_addr == addr) ws.push_back(th);
        std::sort(ws.begin(), ws.end(), [](Thread *a, Thread *b) {
            return a->priority != b->priority ? a->priority < b->priority : a->ready_seq < b->ready_seq;
        });
        s32 n = value < 0 ? (s32)ws.size() : std::min<s32>(value, (s32)ws.size());
        if (g_verbose >= 3) LOG("[arb] signal %08x value %d: %zu waiting, waking %d (lr %08x)\n", addr, value, ws.size(), n, c->r[14]);
        for (s32 i = 0; i < n; i++) {
            ws[i]->wait_result = RES_OK;
            resume_thread(ws[i]);
        }
        reschedule(lk);
        return RES_OK;
    }
    case 1:
    case 2:
    case 3:
    case 4: {
        s32 mv = (s32)r32(addr);
        if (g_verbose >= 3) LOG("[arb] thread %u type %u addr %08x mem %d value %d (lr %08x)\n", t->id, type, addr, mv, value, c->r[14]);
        if (!(mv < value)) return RES_OK;
        if (type == 2 || type == 4) w32(addr, (u32)(mv - 1));
        t->status = TStatus::WaitArb;
        t->arb = arb.get();
        t->arb_addr = addr;
        t->wait_result = RES_OK;
        if (type >= 3 && ns >= 0) {
            u64 gen = t->wait_gen;
            t->wait_result = RES_TIMEOUT;
            add_timeout(now_ns() + (u64)ns, [t, gen] {
                if (t->wait_gen != gen || t->status != TStatus::WaitArb) return;
                t->wait_result = RES_TIMEOUT;
                resume_thread(t);
            });
        }
        block_current(lk);
        return t->wait_result == RES_TIMEOUT ? RES_TIMEOUT : RES_OK;
    }
    }
    return 0xD8E093ED;
}

static std::shared_ptr<WaitObject> waitable(Handle h) {
    return std::dynamic_pointer_cast<WaitObject>(get_object(h));
}

static void svc_locked(CPU *c, u32 imm, Lock &lk) {
    Thread *t = current_thread();
    switch (imm) {
    case 0x01: c->r[0] = svc_control_memory(c); break;
    case 0x02: c->r[0] = svc_query_memory(c); break;
    case 0x03:
        LOG("[svc] ExitProcess\n");
        rt_log_sync();
        _exit(0);
    case 0x08: {  // CreateThread(prio=r0, entry=r1, arg=r2, stack=r3, core=r4)
        s32 prio = (s32)c->r[0];
        auto nt = create_thread(c->r[1], c->r[2], c->r[3], prio, true, (s32)c->r[4]);
        VLOG("[svc] CreateThread entry=%08x arg=%08x stack=%08x prio=%d core=%d -> id %u\n", c->r[1], c->r[2],
             c->r[3], prio, (s32)c->r[4], nt->id);
        c->r[1] = add_handle(nt);
        c->r[0] = RES_OK;
        reschedule(lk);
        break;
    }
    case 0x09:
        VLOG("[svc] ExitThread %u\n", t->id);
        thread_exit_locked(t, lk);
        break;
    case 0x0A: {  // SleepThread
        s64 ns = (s64)((u64)c->r[0] | ((u64)c->r[1] << 32));
        if (ns <= 0) yield_current(lk);
        else sleep_current((u64)ns, lk);
        break;
    }
    case 0x0B: {
        auto th = get<Thread>(c->r[1]);
        if (!th) { c->r[0] = RES_INVALID_HANDLE; break; }
        c->r[1] = (u32)th->priority;
        c->r[0] = RES_OK;
        break;
    }
    case 0x0C: {
        auto th = get<Thread>(c->r[0]);
        if (!th) { c->r[0] = RES_INVALID_HANDLE; break; }
        th->priority = (s32)c->r[1];
        c->r[0] = RES_OK;
        reschedule(lk);
        break;
    }
    case 0x13: {  // CreateMutex(initial=r1)
        auto m = std::make_shared<Mutex>();
        m->name = "mutex@" + std::to_string(c->r[14]);
        if (c->r[1]) m->acquire(t);
        c->r[1] = add_handle(m);
        c->r[0] = RES_OK;
        break;
    }
    case 0x14: {
        auto m = get<Mutex>(c->r[0]);
        if (!m) { c->r[0] = RES_INVALID_HANDLE; break; }
        c->r[0] = m->release(t);
        reschedule(lk);
        break;
    }
    case 0x15: {  // CreateSemaphore(initial=r1, max=r2)
        auto s = std::make_shared<Semaphore>();
        s->name = "sema@" + std::to_string(c->r[14]);
        s->count = (s32)c->r[1];
        s->max = (s32)c->r[2];
        c->r[1] = add_handle(s);
        c->r[0] = RES_OK;
        break;
    }
    case 0x16: {  // ReleaseSemaphore(handle=r1, count=r2) -> r1 old count
        auto s = get<Semaphore>(c->r[1]);
        if (!s) { c->r[0] = RES_INVALID_HANDLE; break; }
        s32 old = s->count;
        if (s->count + (s32)c->r[2] > s->max) { c->r[0] = 0xD8E007FD; break; }
        s->count += (s32)c->r[2];
        s->wakeup_waiters();
        c->r[1] = (u32)old;
        c->r[0] = RES_OK;
        reschedule(lk);
        break;
    }
    case 0x17: {  // CreateEvent(reset=r1)
        auto e = make_event((ResetType)c->r[1], "guest");
        char nm[32];
        snprintf(nm, sizeof nm, "event@%08x", c->r[14]);
        e->name = nm;
        c->r[1] = add_handle(e);
        c->r[0] = RES_OK;
        break;
    }
    case 0x18: {
        auto e = get<Event>(c->r[0]);
        if (!e) {
            LOG("[svc] SignalEvent: bad handle %08x (lr=%08x)\n", c->r[0], c->r[14]);
            c->r[0] = RES_INVALID_HANDLE;
            break;
        }
        e->signal();
        c->r[0] = RES_OK;
        reschedule(lk);
        break;
    }
    case 0x19: {
        auto e = get<Event>(c->r[0]);
        if (!e) { c->r[0] = RES_INVALID_HANDLE; break; }
        e->clear();
        c->r[0] = RES_OK;
        break;
    }
    case 0x1A: {  // CreateTimer(reset=r1)
        auto tm = std::make_shared<Timer>();
        tm->name = "timer@" + std::to_string(c->r[14]);
        tm->reset = (ResetType)c->r[1];
        c->r[1] = add_handle(tm);
        c->r[0] = RES_OK;
        break;
    }
    case 0x1B: {  // SetTimer(handle=r0, interval lo=r1, initial=r2:r3, interval hi=r4)
        auto tm = get<Timer>(c->r[0]);
        if (!tm) { c->r[0] = RES_INVALID_HANDLE; break; }
        tm->initial = (s64)((u64)c->r[2] | ((u64)c->r[3] << 32));
        tm->interval = (s64)((u64)c->r[1] | ((u64)c->r[4] << 32));
        tm->generation++;
        timer_schedule(tm, tm->initial);
        c->r[0] = RES_OK;
        break;
    }
    case 0x1C: {  // CancelTimer
        auto tm = get<Timer>(c->r[0]);
        if (tm) tm->generation++;
        c->r[0] = tm ? RES_OK : RES_INVALID_HANDLE;
        break;
    }
    case 0x1D: {  // ClearTimer
        auto tm = get<Timer>(c->r[0]);
        if (tm) tm->signaled = false;
        c->r[0] = tm ? RES_OK : RES_INVALID_HANDLE;
        break;
    }
    case 0x1E: {  // CreateMemoryBlock(other_perm=r0, addr=r1, size=r2, my_perm=r3)
        auto sm = std::make_shared<SharedMem>();
        sm->backing = c->r[1];
        sm->size = c->r[2];
        sm->my_perm = c->r[3];
        sm->other_perm = c->r[0];
        if (!sm->backing) {
            sm->backing = linear_alloc((sm->size + 0xFFF) & ~0xFFFu);
            memset(gptr(sm->backing), 0, sm->size);
        }
        c->r[1] = add_handle(sm);
        c->r[0] = RES_OK;
        break;
    }
    case 0x1F: {  // MapMemoryBlock(handle, addr, perm, other)
        auto sm = get<SharedMem>(c->r[0]);
        if (!sm) { c->r[0] = RES_INVALID_HANDLE; break; }
        u32 addr = c->r[1];
        if (addr && mem::lent(addr, sm->size)) { c->r[0] = RES_INVALID_ADDRESS; break; }
        VLOG("[svc] MapMemoryBlock %s at %08x (backing %08x size %x)\n", sm->name.c_str(), addr, sm->backing, sm->size);
        if (addr && sm->copies_ok && sm->mapped && sm->backing && addr != sm->backing) {
            memmove(gptr(addr), gptr(sm->backing), sm->size);
            if (std::find(sm->copies.begin(), sm->copies.end(), addr) == sm->copies.end()) sm->copies.push_back(addr);
        } else if (addr && sm->backing && addr != sm->backing) {
            // No aliasing: the block moves to where the game maps it.
            memmove(gptr(addr), gptr(sm->backing), sm->size);
            sm->backing = addr;
            if (sm->on_move) sm->on_move(addr);
        } else if (addr) {
            sm->backing = addr;
        }
        if (addr) sm->mapped = true;
        add_region(addr ? addr : sm->backing, (sm->size + 0xFFF) & ~0xFFFu, c->r[2], 6);
        c->r[0] = RES_OK;
        break;
    }
    case 0x20:
        c->r[0] = RES_OK;
        break;
    case 0x21: {
        c->r[1] = add_handle(std::make_shared<Arbiter>());
        c->r[0] = RES_OK;
        break;
    }
    case 0x22: c->r[0] = svc_arbitrate(c, lk); break;
    case 0x23:
        // (0xFFFF8001, this process, as OpenProcess gives it: closing it is fine)
        c->r[0] = c->r[0] == 0xFFFF8001 || close_handle(c->r[0]) ? RES_OK : RES_INVALID_HANDLE;
        break;
    case 0x24: {  // WaitSynchronization1(handle=r0, ns=r2:r3)
        auto o = waitable(c->r[0]);
        s64 ns = (s64)((u64)c->r[2] | ((u64)c->r[3] << 32));
        if (!o) { c->r[0] = RES_INVALID_HANDLE; break; }
        if (!o->should_wait(t)) {
            o->acquire(t);
            o->after_wakeups();
            c->r[0] = RES_OK;
            break;
        }
        if (ns == 0) { c->r[0] = RES_TIMEOUT; break; }
        if (ns > 100000000) VLOG("[svc] thread %u waits on %s for %lld ms (lr %08x)\n", t->id, o->name.c_str(), (long long)(ns / 1000000), c->r[14]);
        wait_on(t, {o}, false, ns, lk, c, false);
        break;
    }
    case 0x25: {  // WaitSynchronizationN(ns lo=r0, handles=r1, count=r2, all=r3, ns hi=r4) -> r1 index
        s64 ns = (s64)((u64)c->r[0] | ((u64)c->r[4] << 32));
        u32 hp = c->r[1];
        s32 n = (s32)c->r[2];
        bool all = c->r[3] != 0;
        std::vector<std::shared_ptr<WaitObject>> objs;
        for (s32 i = 0; i < n; i++) {
            auto o = waitable(r32(hp + 4 * i));
            if (!o) {
                c->r[0] = RES_INVALID_HANDLE;
                return;
            }
            objs.push_back(o);
        }
        if (all) {
            bool ready = true;
            for (auto &o : objs)
                if (o->should_wait(t)) ready = false;
            if (ready) {
                for (auto &o : objs) o->acquire(t);
                c->r[0] = RES_OK;
                c->r[1] = 0;
                break;
            }
        } else {
            bool done = false;
            for (s32 i = 0; i < n; i++)
                if (!objs[i]->should_wait(t)) {
                    objs[i]->acquire(t);
                    objs[i]->after_wakeups();
                    c->r[0] = RES_OK;
                    c->r[1] = (u32)i;
                    done = true;
                    break;
                }
            if (done) break;
        }
        if (ns == 0 || n == 0) {
            c->r[0] = RES_TIMEOUT;
            if (n == 0 && ns != 0) {
                // waits for nothing: just sleep
                t->status = TStatus::WaitSleep;
                u64 gen = t->wait_gen;
                add_timeout(now_ns() + (u64)std::max<s64>(ns, 0), [t, gen] {
                    if (t->wait_gen == gen && t->status == TStatus::WaitSleep) resume_thread(t);
                });
                block_current(lk);
            }
            break;
        }
        if (ns > 100000000) VLOG("[svc] thread %u waits on %d objects (%s) for %lld ms (lr %08x)\n", t->id, n, objs[0]->name.c_str(), (long long)(ns / 1000000), c->r[14]);
        wait_on(t, objs, all, ns, lk, c, true);
        break;
    }
    case 0x27: {  // DuplicateHandle(r1)
        auto o = get_object(c->r[1]);
        if (!o) { c->r[0] = RES_INVALID_HANDLE; break; }
        c->r[1] = add_handle(o);
        c->r[0] = RES_OK;
        break;
    }
    case 0x28: {
        u64 tk = system_tick();
        c->r[0] = (u32)tk;
        c->r[1] = (u32)(tk >> 32);
        break;
    }
    case 0x29:  // GetHandleInfo
        c->r[1] = 0;
        c->r[2] = 0;
        c->r[0] = RES_OK;
        break;
    case 0x2A: {  // GetSystemInfo(type=r1, param=r2) -> r1:r2
        u32 type = c->r[1], param = c->r[2];
        u64 v = 0;
        if (type == 0) {  // memory usage by region
            // what is in use there, not the region's size: taken from the region's size, it leaves a game nothing free
            const u64 app_used = std::min<u64>(g_game.app_memory, (u64)memory_used());
            if (param == 1) v = app_used;              // application
            else if (param == 2) v = 0x00A00000;       // system
            else if (param == 3) v = 0x00200000;       // base
            else v = app_used + 0x00A00000 + 0x00200000;
        } else if (type == 2) {
            v = 0;
        } else if (type == 26) {
            v = 5;  // number of processes created by the kernel at boot
        }
        c->r[1] = (u32)v;
        c->r[2] = (u32)(v >> 32);
        c->r[0] = RES_OK;
        break;
    }
    case 0x2B: {  // GetProcessInfo(handle=r1, type=r2)
        u32 type = c->r[2];
        u64 v = 0;
        if (type == 0 || type == 2) v = memory_used();
        else if (type == 20) v = mem::FCRAM_PADDR - mem::LINEAR_BASE;  // linear address offset
        c->r[1] = (u32)v;
        c->r[2] = (u32)(v >> 32);
        c->r[0] = RES_OK;
        break;
    }
    case 0x2D: {  // ConnectToPort(name=r1)
        std::string name = read_cstr(c->r[1], 12);
        auto svc = find_port(name);
        if (!svc) {
            LOG("[svc] ConnectToPort(%s): no such port\n", name.c_str());
            c->r[0] = 0xD88007FA;
            break;
        }
        auto s = std::make_shared<Session>();
        s->service = svc;
        s->name = name;
        c->r[1] = add_handle(s);
        c->r[0] = RES_OK;
        break;
    }
    case 0x32: {  // SendSyncRequest(handle=r0)
        auto s = get<Session>(c->r[0]);
        if (!s) {
            LOG("[svc] SendSyncRequest: bad handle %08x\n", c->r[0]);
            c->r[0] = RES_INVALID_HANDLE;
            break;
        }
        c->r[0] = service_request(s, t, lk);
        reschedule(lk);
        break;
    }
    case 0x33:  // OpenProcess(process id=r1): only ever the game's own here, as the pseudo-handle for it
        c->r[1] = 0xFFFF8001;
        c->r[0] = RES_OK;
        break;
    case 0x35:  // GetProcessId
        c->r[1] = 0x28;
        c->r[0] = RES_OK;
        break;
    case 0x70:  // ControlProcessMemory(process=r0, addr0=r1, addr1=r2, size=r3, type=r4, perm=r5)
        // A code patch that runs from the data segment (one makes its code there executable at start): that code was
        // recompiled with the rest (3dsrecomp's image.py "extra_texts"), and guest memory is plain host memory, so nothing to change
        LOG("[svc] ControlProcessMemory %08x size %x type %u perm %u: nothing to do (recompiled code)\n", c->r[1], c->r[3], c->r[4], c->r[5]);
        c->r[0] = RES_OK;
        break;
    case 0x37: {  // GetThreadId(r1)
        auto th = get<Thread>(c->r[1]);
        c->r[1] = th ? th->id : 0;
        c->r[0] = th ? RES_OK : RES_INVALID_HANDLE;
        break;
    }
    case 0x38:  // GetResourceLimit
        c->r[1] = add_handle(self_reslimit);
        c->r[0] = RES_OK;
        break;
    case 0x39:
    case 0x3A: {  // GetResourceLimit{Limit,Current}Values(values=r0, handle=r1, names=r2, count=r3)
        u32 vals = c->r[0], names = c->r[2], n = c->r[3];
        for (u32 i = 0; i < n; i++) {
            u32 name = r32(names + 4 * i);
            u64 v = 0;
            bool limit = imm == 0x39;
            switch (name) {
            case 0: v = limit ? 0x18 : 0x18; break;                                   // priority
            case 1: v = limit ? g_game.app_memory : memory_used(); break;  // commit
            case 2: v = limit ? 32 : live.size(); break;  // (the ones still running: an ended thread gives its place back)
            case 3: v = limit ? 32 : 8; break;
            case 4: v = limit ? 32 : 8; break;
            case 5: v = limit ? 32 : 8; break;
            case 6: v = limit ? 8 : 2; break;
            case 7: v = limit ? 16 : 4; break;
            case 8: v = limit ? 2 : 0; break;
            case 9: v = limit ? 32 : 2; break;
            case 10: v = limit ? 1000 : 0; break;
            }
            w64(vals + 8 * i, v);
        }
        c->r[0] = RES_OK;
        break;
    }
    case 0x3C: {  // Break: the game's panic (failed assertion, pure virtual call...)
        for (int i = 0; i < 16; i += 4)
            LOG("[svc] r%d-r%d: %08x %08x %08x %08x\n", i, i + 3, c->r[i], c->r[i + 1], c->r[i + 2], c->r[i + 3]);
        for (u32 a = c->r[13]; a < c->r[13] + 0x80; a += 16)
            LOG("[svc] stack %08x: %08x %08x %08x %08x\n", a, r32(a), r32(a + 4), r32(a + 8), r32(a + 12));
        log_calls();
        // Said first, as the screen shows only the start: the last thing the game asked for was a system archive its build lacks, and it has
        // opened nothing since. Three testers' game T stopped here with only the numbers below (2026-11-10 to 12): the bad-word list.
        if (const u64 tid = g_missing_system_archive)
#ifdef RECOMP_UNIVERSAL
            FATAL("This game asked for %s from your 3DS (system archive %016llx), which isn't on the card, and stopped. Copy your 3DS's system "
                  "files to the card's 3ds-nx/system_archives folder (the wiki page on 3DS system files says how).\n[svc] Break(%u) from thread %u, "
                  "lr=%08x\n", system_archive_name(tid), (unsigned long long)tid, c->r[0], t->id, c->r[14]);
#else
            FATAL("This game asked for %s from your 3DS (system archive %016llx), which its build doesn't have, and stopped. Build it again with "
                  "your 3DS system files.\n[svc] Break(%u) from thread %u, lr=%08x\n", system_archive_name(tid), (unsigned long long)tid, c->r[0], t->id, c->r[14]);
#endif
        // (the shared font, asked of APT rather than opened: a game built without the system files stopped here, 2026-12-12)
        if (g_missing_shared_font)
#ifdef RECOMP_UNIVERSAL
            FATAL("This game asked for the 3DS shared font (system archive 0004009b00014002), which isn't on the card, and stopped. Copy your "
                  "3DS's system files to the card's 3ds-nx/system_archives folder (the wiki page on 3DS system files says how).\n[svc] Break(%u) "
                  "from thread %u, lr=%08x\n", c->r[0], t->id, c->r[14]);
#else
            FATAL("This game asked for the 3DS shared font (system archive 0004009b00014002), which its build doesn't have, and stopped. "
                  "Build it again with your 3DS system files.\n[svc] Break(%u) from thread %u, lr=%08x\n", c->r[0], t->id, c->r[14]);
#endif
        FATAL("[svc] Break(%u) from thread %u, lr=%08x\n", c->r[0], t->id, c->r[14]);
    }
    case 0x3D: {
        std::string s((const char *)gptr(c->r[0]), (size_t)(s32)c->r[1]);
        LOG("[guest] %s\n", s.c_str());
        c->r[0] = RES_OK;
        break;
    }
    case 0x52:  // StoreProcessDataCache(process, address, size)
    case 0x53:  // FlushProcessDataCache
    case 0x54:  // InvalidateProcessDataCache
        VLOG("[svc] process cache %02x\n", imm);
        gsp_cache_op(c->r[1], c->r[2], imm == 0x54);
        c->r[0] = RES_OK;
        break;
    default:
        LOG("[svc] unimplemented SVC 0x%02x (lr=%08x)\n", imm, c->r[14]);
        c->r[0] = 0xF8C007F4;
        break;
    }
}

KStats kstats;
}  // namespace kernel
extern u64 rt_lookups, rt_lookup_misses;
namespace kernel {

std::string kstats_report(u64 frames) {
    Lock lk(kmutex);
    if (!frames) frames = 1;
    std::vector<std::pair<u64, u32>> s;
    u64 all = 0;
    for (u32 i = 0; i < 128; i++)
        if (kstats.svc[i]) s.push_back({kstats.svc[i], i}), all += kstats.svc[i];
    std::sort(s.rbegin(), s.rend());
    char b[160];
    snprintf(b, sizeof b, "[kstats] per frame: %.1f SVCs, %.1f switches, %.1f wakes from idle;", (double)all / frames, (double)kstats.switches / frames, (double)kstats.wakes / frames);
    std::string out = b;
    for (size_t i = 0; i < s.size() && i < 8; i++) {
        snprintf(b, sizeof b, " %02x:%.1f", s[i].second, (double)s[i].first / frames);
        out += b;
    }
    std::vector<std::pair<u64, std::string>> r;
    for (auto &[k, n] : kstats.requests) r.push_back({n, k});
    std::sort(r.rbegin(), r.rend());
    for (size_t i = 0; i < r.size() && i < 10; i++) {
        snprintf(b, sizeof b, "%s %s %.1f", i ? "," : " | requests:", r[i].second.c_str(), (double)r[i].first / frames);
        out += b;
    }
    snprintf(b, sizeof b, " | indirect jumps %.1f, %.1f not in the cache", (double)rt_lookups / frames, (double)rt_lookup_misses / frames);
    out += b;
    rt_lookups = rt_lookup_misses = 0;
    const bool ipc = kstats.ipc;
    kstats = KStats{};
    kstats.ipc = ipc;
    return out + "\n";
}

volatile u32 svcs;

// What the game asked of the system last, for the log when it stops by its own hand (err:f, Break): "out of resources" says nothing of
// which. Kept all the time, as nothing says beforehand that it will: three short rings, a few words a call. Not kept: the calls made
// thousands of times a second (waits, locks, the clock), unless they were refused. A service's request has one line however often it is
// made (its last arguments and how many times), or a frame's cache flushes would push everything else out.
namespace {
struct Call {
    char service[12];  // empty: an SVC
    u32 num, lr, in[4], result, out, times;
};
template <int N> struct Calls {
    Call c[N];
    u32 n;
    void add_once(const Call &x) {  // the same request with the same answer: its line goes to the end, counted
        const u32 have = std::min<u32>(n, N);
        for (u32 i = 0; i < have; i++) {
            const u32 at = (n - 1 - i) % N;
            if (c[at].num != x.num || c[at].result != x.result || c[at].lr != x.lr || strcmp(c[at].service, x.service)) continue;
            const u32 times = c[at].times + 1;
            for (u32 k = i; k; k--) c[(n - 1 - k) % N] = c[(n - k) % N];
            c[(n - 1) % N] = x, c[(n - 1) % N].times = times;
            return;
        }
        c[n++ % N] = x;
    }
    void add(const Call &x) {
        if (n) {
            Call &l = c[(n - 1) % N];
            if (l.num == x.num && l.lr == x.lr && l.result == x.result && !strcmp(l.service, x.service) && l.in[1] == x.in[1]) {
                l.times++;
                return;
            }
        }
        c[n++ % N] = x;
    }
    void say(const char *what) const {
        LOG("[calls] %s, oldest first (%u):\n", what, n);
        for (u32 i = n > N ? n - N : 0; i < n; i++) {
            const Call &x = c[i % N];
            if (x.service[0])
                LOG("[calls]   %s %08x (%08x %08x %08x) -> %08x, %08x x%u\n", x.service, x.num, x.in[0], x.in[1], x.in[2], x.result, x.out, x.times);
            else
                LOG("[calls]   svc %02x lr %08x (%08x %08x %08x %08x) -> %08x, %08x x%u\n", x.num, x.lr, x.in[0], x.in[1], x.in[2], x.in[3], x.result, x.out, x.times);
        }
    }
};
Calls<48> last_svcs;
Calls<32> last_requests, last_refused;
bool often(u32 imm) {
    switch (imm) {
    case 0x09: case 0x0A: case 0x11: case 0x13: case 0x14: case 0x16: case 0x18: case 0x19: case 0x1D: case 0x22: case 0x23: case 0x24: case 0x25:
    case 0x28: case 0x32: case 0x35: case 0x37: return true;
    }
    return false;
}
}  // namespace
void note_request(const char *service, const IPC &ipc) {
    Call x{};
    snprintf(x.service, sizeof x.service, "%s", service);
    x.num = ipc.word(0), x.in[0] = ipc.word(1), x.in[1] = ipc.word(2), x.in[2] = ipc.word(3);
    x.result = r32(ipc.buf + 4), x.out = r32(ipc.buf + 8), x.times = 1;
    last_requests.add_once(x);
    if (x.result & 0x80000000u) last_refused.add_once(x);
}
void log_calls() {
    last_refused.say("the last the system refused");
    last_requests.say("the last requests to its services");
    last_svcs.say("the last system calls");
    LOG("[calls] memory: %u KB of heap and %u KB of linear in use, of %u KB; %zu threads\n", heap_size >> 10, linear_used >> 10, (u32)(g_game.app_memory >> 10), live.size());
}

void svc_dispatch(CPU *c, u32 imm) {
    while (lock_wanted.load(std::memory_order_relaxed)) std::this_thread::yield();  // lock_soon's caller first
    Lock lk(kmutex);
    parked_here(lk);
    Thread *const t = current_thread();
    t->in_svc = (s32)imm;
    t->in_service = nullptr;
    kstats.svc[imm & 127]++;
    svcs = svcs + 1;
    flush_deferred();
    static int svclog = getenv("RECOMP_SVCLOG") ? atoi(getenv("RECOMP_SVCLOG")) : -1;
    if (svclog >= 0 && (svclog == 0 || current_thread()->id == (u32)svclog))
        LOG("[svc %u] %02x lr=%08x r0=%08x r1=%08x r2=%08x r3=%08x\n", current_thread()->id, imm, c->r[14], c->r[0],
            c->r[1], c->r[2], c->r[3]);
    Call call{{}, imm, c->r[14], {c->r[0], c->r[1], c->r[2], c->r[3]}, 0, 0, 1};
    svc_locked(c, imm, lk);
    t->in_svc = -1;
    call.result = c->r[0], call.out = c->r[1];
    if (imm == 0x39 || imm == 0x3A) call.in[1] = r32(call.in[2]), call.out = r32(call.in[0]);  // (the first limit asked for, and its value)
    const bool value = imm == 0x0A || imm == 0x11 || imm == 0x28;  // (their r0 is no result)
    if (!often(imm)) last_svcs.add(call);
    if (!value && (call.result & 0x80000000u)) last_refused.add_once(call);
}

// The guest functions (f_<address>) on a thread's host stack, innermost first: a thread that spins without SVCs
// shows only a stale pc otherwise, and a waiting one shows where it waits from.
#ifdef __WIIU__
static std::string guest_backtrace(Thread *) { return ""; }
#else
static std::string guest_backtrace(Thread *t) {
    if (!t->mach || pthread_mach_thread_np(pthread_self()) == t->mach) return "";
    u64 pcs[64];
    int n = 0;
    if (thread_suspend(t->mach) != KERN_SUCCESS) return "";
    arm_thread_state64_t st;
    mach_msg_type_number_t cnt = ARM_THREAD_STATE64_COUNT;
    if (thread_get_state(t->mach, ARM_THREAD_STATE64, (thread_state_t)&st, &cnt) == KERN_SUCCESS) {
        pcs[n++] = arm_thread_state64_get_pc(st);
        pcs[n++] = arm_thread_state64_get_lr(st);
        u64 fp = arm_thread_state64_get_fp(st);
        // frame records are {previous fp, return address}; stop at anything that does not look like one
        for (int i = 0; i < 60 && fp && !(fp & 7) && n < 64; i++) {
            u64 *rec = (u64 *)fp;
            pcs[n++] = rec[1];
            if (rec[0] <= fp) break;
            fp = rec[0];
        }
    }
    thread_resume(t->mach);
    std::string out;
    const void *last = nullptr;
    for (int i = 0; i < n; i++) {
        Dl_info di;
        if (!dladdr((void *)(pcs[i] & 0x0000FFFFFFFFFFFFull), &di) || !di.dli_sname) continue;
        if (strncmp(di.dli_sname, "f_", 2) || di.dli_saddr == last) continue;
        last = di.dli_saddr;
        out += out.empty() ? " in " : " < ";
        out += di.dli_sname + 2;
    }
    return out;
}
#endif

// Return addresses on a thread's guest stack, innermost first: words above its stack pointer that point into the program's text just
// after a call (bl, or blx to a register). The recompiled code keeps the game's pushes in guest memory, so this names the functions a
// thread that spins without SVCs is inside, where the host's stack can't be read (one game's main thread ran at 100% with no frames
// after a level, 17 of 24 samples at one stale pc: console log, 2026-12-05). A guess: a stale word that looks like one is listed too.
static std::string guest_stack_scan(const Thread *t) {
    const u32 sp = t->cpu.r[13] & ~3u, lo = g_game.text_addr, hi = g_game.text_addr + g_game.text_size;
    if (!hi || sp < 0x1000 || sp >= 0x1fffe000u) return "";
    std::string out;
    int found = 0;
    for (u32 i = 0; i < 1024 && found < 12; i++) {
        const u32 v = r32(sp + 4 * i);
        if (v < lo + 4 || v >= hi || (v & 3)) continue;
        const u32 w = r32(v - 4);
        if ((w & 0x0f000000) != 0x0b000000 && (w & 0x0ffffff0) != 0x012fff30) continue;
        char b[16];
        snprintf(b, sizeof b, "%s%08x", found ? " < " : " stack: ", v);
        out += b;
        found++;
    }
    return out;
}

// Debugging (RECOMP_MEMDUMP): the data/bss segment and every mapped region, one file each
// (<prefix>_<address>.bin), for diffing snapshots taken at different moments
void dump_memory(const char *prefix) {
    Lock lk(kmutex);
    auto put = [&](u32 base, u32 size) {
        char name[256];
        snprintf(name, sizeof name, "%s_%08x.bin", prefix, base);
        if (FILE *f = fopen(name, "wb")) {
            fwrite(gptr(base), 1, size, f);
            fclose(f);
        }
    };
    put(g_game.data_addr, g_game.data_size + g_game.bss_size);
    for (auto &[base, r] : regions)
        if (r.perm & 1) put(base, r.size);
}

bool guest_idle() { return running == nullptr; }

void dump_threads() {
    Lock lk(kmutex);
    static const char *st[] = {"ready", "running", "wait-sync", "sleep", "wait-arb", "dormant", "dead"};
    if (!tq.q.empty()) LOG("[timers] %u pending, the next one %lld us from now\n", (u32)tq.q.size(), (long long)(tq.q.begin()->first - now_ns()) / 1000);
    LOG("[threads] %zu, %zu of them ended\n", threads.size(), threads.size() - live.size());
    for (Thread *t : live) {
        std::string w;
        for (auto &o : t->wait_objs) w += " " + (o->name.empty() ? std::string("?") : o->name);
        if (t->status != TStatus::Dead && t->status != TStatus::Dormant) w += guest_backtrace(t);
        if (t->status == TStatus::Running || t->status == TStatus::Ready) {
            char regs[160];  // (as last stored: a function in the middle of its work keeps some in the host's registers)
            snprintf(regs, sizeof regs, " r0-r12 %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x", t->cpu.r[0], t->cpu.r[1],
                     t->cpu.r[2], t->cpu.r[3], t->cpu.r[4], t->cpu.r[5], t->cpu.r[6], t->cpu.r[7], t->cpu.r[8], t->cpu.r[9], t->cpu.r[10],
                     t->cpu.r[11], t->cpu.r[12]);
            w += regs;
        }
        if (t->status != TStatus::Dead && t->status != TStatus::Dormant) w += guest_stack_scan(t);
        LOG("[thread %u] core %d prio %d %s pc=%08x lr=%08x sp=%08x arb=%08x%s\n", t->id, t->core, t->priority, st[(int)t->status],
            t->cpu.pc, t->cpu.r[14], t->cpu.r[13], t->arb_addr, w.c_str());
    }
    gsp_describe();
}

void describe_hang(char *out, size_t n) {
    size_t at = 0;
    auto put = [&](const char *fmt, auto... a) {
        if (at < n) at += std::max(0, snprintf(out + at, n - at, fmt, a...));
    };
    const bool free_now = kmutex.try_lock();
    if (free_now) kmutex.unlock();
    const Thread *r = running;
    put("kernel lock: %s; the running guest thread: %u", free_now ? "free" : "held", r ? r->id : 0);
    if (r && r->in_svc >= 0 && r->in_service) put(" (in %s command %08x)", r->in_service, r->in_cmd);
    else if (r && r->in_svc >= 0) put(" (in svc %02x)", (unsigned)r->in_svc);
    put("\n");
    static const char *st[] = {"ready", "running", "wait-sync", "sleep", "wait-arb", "dormant", "dead"};
    const size_t count = threads.size();
    for (size_t i = 0; i < count && at < n; i++) {
        const Thread *t = threads[i].get();
        if (!t || t->status == TStatus::Dead) continue;
        put("thread %u prio %d %s pc=%08x lr=%08x sp=%08x svc=%d%s%s\n", t->id, t->priority, st[(int)t->status], t->cpu.pc, t->cpu.r[14],
            t->cpu.r[13], t->in_svc, t->in_service ? " " : "", t->in_service ? t->in_service : "");
    }
}

// ---------------------------------------------------------------- boot
void start(const BootInfo &bi) {
    boot_ns = now_ns();
    linear_free[mem::LINEAR_BASE] = mem::LINEAR_SIZE - 0x00200000;  // (a little kept for the system)
#ifdef __WIIU__
    OSInitEvent(&tq_event, FALSE, OS_EVENT_MODE_AUTO);
    tq_event_ready = true;
    // From a megabyte clear of the program (its data and bss come last) to the heap. A game with modules has ldr:ro put them where it says,
    // anywhere in the code's region, which ends at 0x04000000: only what is past that is lent then. game P's field modules
    // landed on the host's threads, and the game froze as it loaded its first route (2026-11-13).
    const u32 clear = ((g_game.data_addr + g_game.data_size + g_game.bss_size + 0xFFFFF) & ~0xFFFFFu) + 0x100000;
    mem::lend(ro_has_modules() ? std::max(clear, 0x04000000u) : clear, mem::HEAP_BASE);
#endif
    tq.th = std::thread(timeout_thread);
    tq.th.detach();
    u32 stack_top = mem::STACK_TOP;
    add_region(stack_top - bi.stack_size, bi.stack_size, 3, 7);
    Lock lk(kmutex);
    auto t = create_thread(bi.entry, 0, stack_top, bi.priority, true);
    t->name = "main";
    schedule_async();
}

}  // namespace kernel

extern "C" void rt_svc(CPU *c, u32 imm) { kernel::svc_dispatch(c, imm); }

volatile u32 rt_preempt_flag;

// An exclusive store always succeeds in the translated code, which is right as long as nobody else runs between it and its load. A loop may well
// have its backward branch there (a compiler's order for one that takes an interrupt out of GSP's queue: an interrupt that came just then was
// written over, and its game waited for it for ever). A 3DS makes that store fail; here the thread keeps the CPU until it is done. pc: where
// the branch goes, from where a store comes before a load
static bool between_exclusives(u32 pc) {
    if (pc & 3) return false;  // (Thumb has none)
    for (int i = 0; i < 24; i++, pc += 4) {
        const u32 w = r32(pc);
        if ((w & 0x0f8000f0) == 0x01800090) return !(w & 0x00100000);  // LDREX, STREX and those of other sizes
        if ((w & 0x0f000000) == 0x0b000000 || (w & 0x0f000000) == 0x0f000000 || (w & 0x0fffffd0) == 0x012fff10 || w == 0xf57ff01f) return false;  // BL, SVC, BX, CLREX
        if ((w & 0xff000000) == 0xea000000) pc += 4 + (u32)((s32)(w << 8) >> 6);
    }
    return false;
}

extern "C" void rt_preempt(CPU *c) {
    using namespace kernel;
    static u32 put_off;  // (a guard: no loop stays there)
    if (put_off < 64 && between_exclusives(c->pc)) {
        put_off++;
        return;  // (the flag stays up: at the next branch, then)
    }
    put_off = 0;
    Lock lk(kmutex);
    parked_here(lk);
    rt_preempt_flag = 0;
    flush_deferred();
    reschedule(lk);
}
