// A small Horizon (3DS) kernel: handles, threads on host pthreads with a single-runner scheduler,
// synchronisation objects, shared memory and sessions to HLE services.
#pragma once
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "rt.h"

using Handle = u32;

namespace kernel {
std::string save_root();  // <save base>/<title id>: saves, log.txt
// The save slot the game plays on (1-9, chosen before it starts: port/switch/launch_switch.cpp), and the folder of its savedata/ and
// extdata/: save_root() itself for slot 1 (every save made before slots), <save root>/slot<n> for the others
extern int g_save_slot;
std::string save_data_root();
u32 alloc_linear(u32 size);  // (lock held) linear heap memory for HLE objects the GPU may read (0 if none)

constexpr u32 RES_OK = 0;
constexpr u32 RES_TIMEOUT = 0x09401BFE;
constexpr u32 RES_INVALID_HANDLE = 0xD8E007F7;
constexpr u32 RES_INVALID_ADDRESS = 0xE0E01BF5;
constexpr u32 RES_OUT_OF_MEMORY = 0xD86007F3;
constexpr u32 RES_NOT_FOUND = 0xD88007FA;
constexpr u32 RES_INVALID_COMBINATION = 0xE0E01BEE;
constexpr u32 RES_NOT_AUTHORIZED = 0xD9001BEA;
constexpr u32 RES_SESSION_CLOSED = 0xC920181A;

constexpr Handle CURRENT_THREAD = 0xFFFF8000;
constexpr Handle CURRENT_PROCESS = 0xFFFF8001;

enum class Type { Event, Mutex, Semaphore, Timer, Thread, Process, Arbiter, SharedMem, Port, Session, ResLimit };
enum ResetType { ONESHOT = 0, STICKY = 1, PULSE = 2 };

struct Thread;
struct Service;

struct Object : std::enable_shared_from_this<Object> {
    virtual ~Object() = default;
    virtual Type type() const = 0;
    std::string name;
};
using ObjPtr = std::shared_ptr<Object>;

struct WaitObject : Object {
    std::vector<Thread *> waiters;
    virtual bool should_wait(Thread *t) = 0;
    virtual void acquire(Thread *t) = 0;
    virtual void after_wakeups() {}
    void add_waiter(Thread *t);
    void remove_waiter(Thread *t);
    void wakeup_waiters();  // (kernel lock held) after this object's state changed
};

struct Event : WaitObject {
    ResetType reset = ONESHOT;
    bool signaled = false;
    Type type() const override { return Type::Event; }
    bool should_wait(Thread *) override { return !signaled; }
    void acquire(Thread *) override {
        if (reset == ONESHOT) signaled = false;
    }
    void after_wakeups() override {
        if (reset == PULSE) signaled = false;
    }
    void signal();
    void clear() { signaled = false; }
};

struct Mutex : WaitObject {
    Thread *owner = nullptr;
    u32 lock_count = 0;
    Type type() const override { return Type::Mutex; }
    bool should_wait(Thread *t) override { return owner && owner != t; }
    void acquire(Thread *t) override;
    u32 release(Thread *t);
};

struct Semaphore : WaitObject {
    s32 count = 0, max = 0;
    Type type() const override { return Type::Semaphore; }
    bool should_wait(Thread *) override { return count <= 0; }
    void acquire(Thread *) override { count--; }
};

struct Timer : WaitObject {
    ResetType reset = ONESHOT;
    bool signaled = false;
    s64 initial = 0, interval = 0;
    u64 generation = 0;
    Type type() const override { return Type::Timer; }
    bool should_wait(Thread *) override { return !signaled; }
    void acquire(Thread *) override {
        if (reset == ONESHOT) signaled = false;
    }
    void after_wakeups() override {
        if (reset == PULSE) signaled = false;
    }
    void fire();
};

enum class TStatus { Ready, Running, WaitSync, WaitSleep, WaitArb, Dormant, Dead };

struct Thread : WaitObject {
    u32 id = 0;
    s32 priority = 0x30;
    TStatus status = TStatus::Dormant;
    CPU cpu{};
    u32 tls = 0;
    u32 entry = 0;
    std::condition_variable cv;
    std::thread host;
    unsigned mach = 0;  // host thread's Mach port (thread dumps sample its stack for the guest call chain)
    u64 ready_seq = 0;
    s32 core = 0;        // the core it was made for: 0 the game's own, 1 the second one (-2, the process's own, is 0 here)
    bool woken = false;  // made ready by what it waited for, not by giving way (beside, kernel.cpp)
    u64 beside_since = 0;  // runs beside a thread of the other core since then (real ns), 0 not
    // of one made for the second core (turn_over, kernel.cpp), in the guest clock's ns
    u64 got = 0;            // when it was given the CPU last
    u64 given = 0;          // the same, in the trace's time (trace.h)
    u64 since = 0, waited = 0, waits_since = 0;  // how long it has waited for something since then; since when it does now, 0 not
    u64 rest_until = 0;     // one that never waits, or works long without: the first core's threads go before it until then
    u64 burst = 0;          // (the second core's) how long it has had the CPU since it last waited, but for this time
    bool restless = false;
    // waiting
    std::vector<std::shared_ptr<WaitObject>> wait_objs;
    bool wait_all = false;
    bool wait_out_index = false;
    u32 wait_result = 0;
    s32 wait_index = 0;
    u64 wait_gen = 0;
    u32 arb_addr = 0;
    Object *arb = nullptr;
    // what it's doing under the kernel lock, for lock_soon's report: the SVC it's in (-1: none) and, in a service call, the service and command
    s32 in_svc = -1;
    const char *in_service = nullptr;
    u32 in_cmd = 0;
    Type type() const override { return Type::Thread; }
    bool should_wait(Thread *) override { return status != TStatus::Dead; }
    void acquire(Thread *) override {}
};

struct Arbiter : Object {
    Type type() const override { return Type::Arbiter; }
};

struct SharedMem : Object {
    u32 backing = 0;  // guest address of the memory
    u32 size = 0;
    u32 my_perm = 0, other_perm = 0;
    void (*on_move)(u32 addr) = nullptr;  // fix up contents after MapMemoryBlock moved the block
    // Mapped again at another address: with copies_ok the block stays where it was first mapped and the new address gets a copy,
    // which the service keeps up to date (no aliasing here). One game's mod maps ir:rst at 0x13F00000 and reads it there, then libctru's
    // irrstInit in the same mod maps it again elsewhere: moved, the mod's first copy stopped changing and ZR did nothing (2026-12-08).
    bool copies_ok = false, mapped = false;
    std::vector<u32> copies;
    Type type() const override { return Type::SharedMem; }
};

struct Session : Object {
    std::shared_ptr<Service> service;
    Type type() const override { return Type::Session; }
};

struct ResLimit : Object {
    Type type() const override { return Type::ResLimit; }
};

struct Process : Object {
    Type type() const override { return Type::Process; }
};

// ---- the kernel
extern std::mutex kmutex;  // guards all kernel and HLE service state
using Lock = std::unique_lock<std::mutex>;
// The kernel lock for a host thread that can't wait for it, as the sound's can't. Guest threads let it in ahead of their next SVC, so one calling
// in a tight loop can't keep the lock from it, and a call that holds the lock for longer than about a millisecond is not waited for: false, and
// once the lock is had again the log says what held it and for how long.
bool lock_soon(Lock &lk);

Handle add_handle(ObjPtr o);
ObjPtr get_object(Handle h);
template <typename T>
std::shared_ptr<T> get(Handle h) {
    auto o = get_object(h);
    return std::dynamic_pointer_cast<T>(o);
}
bool close_handle(Handle h);

Thread *current_thread();
std::shared_ptr<Thread> create_thread(u32 entry, u32 arg, u32 stack_top, s32 prio, bool start, s32 core = 0);
void set_second_core(bool on);  // a thread of the 3DS's second core gets the CPU from one of the first's at the same priority (kernel.cpp); on until told
void resume_thread(Thread *t);         // (lock held) make a waiting thread ready
void schedule_async();                 // (lock held) from a host thread: run someone if idle
void run_when_quiescent(std::function<void()> fn);  // (lock held) run fn when no guest code is executing
void reschedule(Lock &lk);             // (lock held, from a guest thread) yield to a higher priority thread
void block_current(Lock &lk);          // (lock held) the current thread waits until resumed
void sleep_current(u64 ns, Lock &lk);  // (lock held) the current thread sleeps for ns of guest time
// (lock held, from a guest thread) Runs work with the lock released and the CPU given to the other guest threads, as a thread waiting on a
// service leaves it to them on a 3DS; back once work is done and this thread has the CPU again.
void run_blocked(Lock &lk, const std::function<void()> &work);
// The frontend, about to end the process: the game's threads kept out of host calls (run_blocked) and of the kernel, whose lock this
// takes and keeps. True once no such call is in flight; false after wait_ms without that (the frontend ends the process anyway).
bool stop_for_exit(int wait_ms);
void let_go_for_exit();  // (after it said true) the lock it kept
u64 now_ns();   // the guest clock: real time scaled by the game speed
u64 real_ns();
void set_clock_speed(u32 percent);
u64 system_tick();
void add_timeout(u64 deadline_ns, std::function<void()> fn);  // (lock held) run fn (lock held) at deadline
void timers_poke();  // have the timer thread look at its queue now

std::shared_ptr<Event> make_event(ResetType rt, const char *name);
void svc_dispatch(CPU *c, u32 imm);
void dump_threads();
// For a hang report (the Switch frontend's): who has the kernel lock and what each guest thread is doing, read without taking it (a stale
// answer at worst: threads are never freed). Into out, at most n bytes.
void describe_hang(char *out, size_t n);
bool guest_idle();  // no guest thread wants the CPU right now (any thread; for statistics)
// How busy the kernel is: SVCs by number, thread switches, and with `ipc` on, service requests by service and command. kstats_report() says
// how many of each per frame since the last report and starts over (lock not held).
struct KStats {
    u64 svc[128], switches, wakes;
    bool ipc;
    std::map<std::string, u64> requests;
};
extern KStats kstats;
std::string kstats_report(u64 frames);
void *guest_host_thread(u32 i);  // (Wii U, for hang reports) the OSThread behind slot i of 64, or null
void dump_memory(const char *prefix);  // RECOMP_MEMDUMP
bool guest_readable(u32 addr, u32 size);
bool guest_readable_locked(u32 addr, u32 size);  // same check with the HLE kernel lock already held
bool guest_writable(u32 addr, u32 size);  // entire range must be mapped writable, without overflow
// The memory a game changes, for what reads or writes it from outside (cheats.cpp): its data, its heaps and stacks, as [first, one past
// the last) by address, those that touch made one
std::vector<std::pair<u32, u32>> writable_ranges();
bool guest_busy();  // a guest thread is running (not all waiting)  // mapped and readable (host-side reads of game state)

struct BootInfo {
    u32 entry;
    u32 stack_size;
    s32 priority;
    u64 program_id;
};
[[noreturn]] void boot(const BootInfo &bi);  // starts the main guest thread; returns on the host main thread
void start(const BootInfo &bi);

extern u32 heap_size, linear_used;
extern volatile u32 svcs;  // system calls the game has made: while it moves the game is at work, whatever it draws (the Wii U's watchdog)
}  // namespace kernel
