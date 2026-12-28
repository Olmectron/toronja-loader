// Logging, guest memory reservation, and the address -> recompiled function dispatcher.
#ifdef __WIIU__
#include <coreinit/memdefaultheap.h>
#include <coreinit/memexpheap.h>
#include <malloc.h>
#elif defined(__SWITCH__)
#include <malloc.h>
#include <dlfcn.h>
#include <pthread.h>
#else
#include <sys/mman.h>
#include <dlfcn.h>
#endif
#include <unistd.h>

#include <TargetConditionals.h>

#include <setjmp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <mutex>

#include "kernel.h"
#include "loader.h"
#include "rt.h"

#if defined(__SWITCH__) || defined(TORONJA_DESKTOP)
#define LOG_THREAD  // the log is written by a thread of its own
#endif

u8 *g_mem;
int g_verbose;
static std::mutex log_mutex;
static FILE *log_file;
void (*g_fatal_hook)(const char *msg);
void watch_report();

u64 g_frame;

static std::string log_path;

#ifdef __WIIU__
// On the console a line only goes into memory here. The PC reads it over the network (rt_log_read, port/wiiu/net_console.cpp), and rt_log_sync takes it to the card once, when the
// game ends. Threads that can't wait log too, holding locks the rest of the game needs (the GPU thread's surface lines come in bursts at every scene load), and the card can
// take a long time to answer, so nothing about logging touches it while the game runs, including at start-up.
static constexpr u32 LOG_RING = 1 << 18;
static char *log_ring, *log_copy;  // from the heap, not half a megabyte more for the system's loader to set up
static u64 log_in, log_out;
static std::mutex log_card_mutex;

static void log_put(const char *s, u32 n) {
    std::lock_guard<std::mutex> lk(log_mutex);
    if (!log_ring) {
        log_ring = (char *)malloc(LOG_RING * 2);
        if (!log_ring) return;
        log_copy = log_ring + LOG_RING;
    }
    for (u32 i = 0; i < n; i++) log_ring[((u32)log_in + i) & (LOG_RING - 1)] = s[i];
    log_in += n;
}

void rt_log_open(const std::string &path) { log_path = path; }

void rt_log_sync() {
    std::lock_guard<std::mutex> card(log_card_mutex);
    u32 n;
    {
        std::lock_guard<std::mutex> lk(log_mutex);
        if (!log_ring) return;
        if (log_in - log_out > LOG_RING) log_out = log_in - LOG_RING;  // the oldest lines are gone
        n = (u32)(log_in - log_out);
        for (u32 i = 0; i < n; i++) log_copy[i] = log_ring[((u32)log_out + i) & (LOG_RING - 1)];
        log_out = log_in;
    }
    if (!n || log_path.empty()) return;
    static bool started;
    if (!started) {
        started = true;
        remove((log_path + ".prev").c_str());
        rename(log_path.c_str(), (log_path + ".prev").c_str());
    }
    if (FILE *f = fopen(log_path.c_str(), "a")) {
        fwrite(log_copy, 1, n, f);
        fclose(f);
    }
}

// What's new since *pos, for a reader with its own place in the log
u32 rt_log_read(u64 &pos, char *out, u32 max) {
    std::lock_guard<std::mutex> lk(log_mutex);
    if (!log_ring) return 0;
    if (log_in - pos > LOG_RING) pos = log_in - LOG_RING;
    const u32 n = (u32)std::min<u64>(log_in - pos, max);
    for (u32 i = 0; i < n; i++) out[i] = log_ring[((u32)pos + i) & (LOG_RING - 1)];
    pos += n;
    return n;
}

// Debug aid ("logsync" in the data folder, frontend_wiiu.cpp): every line goes to the card as it's logged, so a crash that takes the whole
// program down (Cemu, which dies on a bad guest access) still leaves the lines that led up to it. Slow; never for play.
bool g_log_each_line;

void rt_log(const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    char line[2080];
    const int n = snprintf(line, sizeof line, "%6llu %s", (unsigned long long)g_frame, msg);
    log_put(line, std::min<u32>((u32)std::max(n, 0), sizeof line - 1));
    if (g_log_each_line) rt_log_sync();
}
#else
#ifdef LOG_THREAD
bool g_log_each_line;  // every line to the card as it's logged (slow: only for a start the last start didn't get through)
// On the Switch a line only goes into memory here; a thread of its own takes the lines to the card every 100 ms. Each line used to be
// written and flushed by the thread that logged it, under one lock every thread shares, with an fsync every 250 ms: while the game read
// its files the card took 100 to 150 ms a line, and the GPU thread, logging two lines for each new shader as game K entered an area,
// presented 1 to 7 frames a second with the CPU at 1785 MHz (console, 2026-12-08). rt_log_sync (closing, a FATAL, exit) takes what is
// queued to the card at once.
extern "C" u32 svcSetThreadPriority(u32 handle, u32 priority);  // (libnx; its header isn't included in the runtime)
static std::mutex log_q_mutex;
static std::string log_q;
static u64 log_lost;
static constexpr size_t LOG_Q_MAX = 4u << 20;
static bool log_dirty;  // written since the last fsync

// the queued lines to the file (log_mutex held); fsync at most every 250 ms, or now with sync
static void log_drain(bool sync) {
    std::string s;
    u64 lost;
    {
        std::lock_guard<std::mutex> q(log_q_mutex);
        s.swap(log_q);
        lost = log_lost;
        log_lost = 0;
    }
    if (!log_file) return;
    if (lost)
        fprintf(log_file, "%6llu [log] %llu bytes of lines lost: the card took them slower than they came\n", (unsigned long long)g_frame,
                (unsigned long long)lost);
    if (!s.empty() || lost) {
        fwrite(s.data(), 1, s.size(), log_file);
        fflush(log_file);
        log_dirty = true;
    }
    // libnx commits a file's writes to the card only on fsync or close: a game closed from HOME kept none
    static auto last_sync = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    const auto now = std::chrono::steady_clock::now();
    if (log_dirty && (sync || now - last_sync >= std::chrono::milliseconds(250))) {
        fsync(fileno(log_file));
        last_sync = now;
        log_dirty = false;
    }
}

// The log's level (rt.h's rt_log_set_level; the in-game menu's Advanced, per game, 2026-12-08). Normal leaves out the lines that repeat
// while the game plays, chosen by the start of their format so they cost no formatting: game K's log of 18 minutes was 5571 lines, 600 KB,
// and 3536 were [gl] lines, 1334 of them one per shader compiled and 1090 ten summaries every 10 s; then [watch] 1207, [lock] 199, [gl
// test] 150. Crashes only keeps the last 256 KB of lines in memory (log_ring), written with a crash, a FATAL or a freeze (rt_log_crash).
static std::atomic<int> log_level{LOG_NORMAL};
static constexpr size_t LOG_RING_SIZE = 256u << 10;
static char *log_ring;  // (allocated at the first line kept there)
static size_t log_ring_at;
static bool log_ring_full;
static const char *const k_log_repeating[] = {
    "[gl] compiling ", "[gl] the fragment shader ", "[gl] the vertex shader ", "[gl] uber shader", "[gl] time in the last",
    "[gl] textures per draw", "[gl] textures deleted", "[gl] texture copies", "[gl] targets brought", "[gl] shaders: ",
    "[gl] shader wait:", "[gl] render targets:", "[gl] of that third", "[gl] lighting tables", "[gl] fills also", "[gl test]",
    "[lock]", "[dk] compiled here", "[dk] last ",
};
static bool log_repeating(const char *fmt) {
    if (fmt[0] != '[') return false;
    for (const char *p : k_log_repeating)
        if (!strncmp(fmt, p, strlen(p))) return true;
    return false;
}
// a line into the ring (log_q_mutex held)
static void ring_put(const char *s, size_t n) {
    if (!log_ring && !(log_ring = (char *)malloc(LOG_RING_SIZE))) return;
    for (size_t i = 0; i < n; i++) {
        log_ring[log_ring_at++] = s[i];
        if (log_ring_at == LOG_RING_SIZE) log_ring_at = 0, log_ring_full = true;
    }
}
// the ring's lines into the queue, oldest first, from the first whole line (log_q_mutex held); the ring empty after
static void ring_to_queue(const char *why) {
    if (!log_ring || (!log_ring_at && !log_ring_full)) return;
    char head[160];
    snprintf(head, sizeof head, "%6llu [log] crashes-only log: the last lines kept in memory, written for %s\n", (unsigned long long)g_frame, why);
    log_q += head;
    std::string s;
    if (log_ring_full) s.append(log_ring + log_ring_at, LOG_RING_SIZE - log_ring_at);
    s.append(log_ring, log_ring_at);
    size_t from = 0;
    if (log_ring_full) {
        const size_t nl = s.find('\n');
        from = nl == std::string::npos ? s.size() : nl + 1;
    }
    log_q.append(s, from, std::string::npos);
    log_q += "------ [log] (end of the lines kept in memory)\n";
    log_ring_at = 0, log_ring_full = false;
}

static void *log_writer(void *) {
    svcSetThreadPriority(0xFFFF8000u, 0x3B);  // (the current thread) below the game's and the GPU's threads
    for (;;) {
        usleep(100000);
        std::lock_guard<std::mutex> lk(log_mutex);
        log_drain(false);
    }
    return nullptr;
}
#endif

void rt_log_open(const std::string &path) {
    std::lock_guard<std::mutex> lk(log_mutex);
    remove((path + ".prev").c_str());  // rename onto an existing file fails on the Switch (and on Windows): the last run's log was lost
    rename(path.c_str(), (path + ".prev").c_str());
    log_file = fopen(path.c_str(), "w");
    log_path = path;
#ifdef LOG_THREAD
    static bool writer;
    if (!writer) {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 64 << 10);
        pthread_t t;
        writer = pthread_create(&t, &attr, log_writer, nullptr) == 0;
        if (writer) pthread_detach(t);
        pthread_attr_destroy(&attr);
    }
#endif
}

void rt_log_sync() {
    std::lock_guard<std::mutex> lk(log_mutex);
    if (!log_file) return;
#ifdef LOG_THREAD
    log_drain(true);
#else
    fclose(log_file);
    log_file = fopen(log_path.c_str(), "a");
#endif
}

// The log as it is now, for a reader while the game runs (the Switch's file server): the card won't open a file a second time while
// it's open for writing, so it's closed, read and opened again, the lines of other threads waiting meanwhile. False: not this path.
bool rt_log_read_whole(const std::string &path, std::string &out) {
    std::lock_guard<std::mutex> lk(log_mutex);
    if (path != log_path || !log_file) return false;
#ifdef LOG_THREAD
    log_drain(false);
#endif
    fclose(log_file);
    out.clear();
    if (FILE *f = fopen(log_path.c_str(), "rb")) {
        char buf[65536];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
        fclose(f);
    }
    log_file = fopen(log_path.c_str(), "a");
    return true;
}

#ifdef LOG_THREAD
void rt_log_set_level(int level) {
    level = std::clamp(level, (int)LOG_CRASHES, (int)LOG_DETAILED);
    const int was = log_level.exchange(level);
    if (was == level) return;
    std::lock_guard<std::mutex> q(log_q_mutex);
    if (was == LOG_CRASHES) ring_to_queue("the change to another level");  // (what was kept, not lost)
    static const char *const k_name[] = {"crashes only", "normal", "detailed"};
    char b[96];
    snprintf(b, sizeof b, "%6llu [log] level: %s\n", (unsigned long long)g_frame, k_name[level]);
    log_q += b;
}
int rt_log_level() { return log_level.load(std::memory_order_relaxed); }
void rt_log_crash(const char *why) {
    {
        std::lock_guard<std::mutex> q(log_q_mutex);
        ring_to_queue(why);
    }
    rt_log_sync();
}
#else
void rt_log_set_level(int) {}
int rt_log_level() { return LOG_DETAILED; }
void rt_log_crash(const char *) {}
#endif

void rt_log(const char *fmt, ...) {
#ifdef LOG_THREAD
    {
        const int level = log_level.load(std::memory_order_relaxed);
        if (level == LOG_NORMAL && log_repeating(fmt)) return;
        char msg[2048];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        char line[2080];
        const int n = snprintf(line, sizeof line, "%6llu %s", (unsigned long long)g_frame, msg);
        const size_t len = std::min<size_t>((size_t)std::max(n, 0), sizeof line - 1);
        {
            std::lock_guard<std::mutex> q(log_q_mutex);
            if (level == LOG_CRASHES) ring_put(line, len);
            else if (log_q.size() + len <= LOG_Q_MAX) log_q.append(line, len);  // (before rt_log_open too: the first drain writes them)
            else log_lost += len;
        }
        if (level != LOG_CRASHES) fwrite(line, 1, len, stderr);  // (nxlink, when it's on)
        if (g_log_each_line) rt_log_sync();  // (a start the last one didn't get through: frontend_switch.cpp, start_marker)
        return;
    }
#endif
    std::lock_guard<std::mutex> lk(log_mutex);
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "%6llu %s", (unsigned long long)g_frame, msg);
    fflush(stderr);
    if (log_file) {
        fprintf(log_file, "%6llu %s", (unsigned long long)g_frame, msg);
        fflush(log_file);
#ifdef LOG_THREAD
        // libnx commits a file's writes to the card only on fsync or close: a game closed from HOME kept none. At most every 250 ms (each
        // one holds this lock while the card writes); a FATAL syncs at once, the lines before it with it
        static auto last_sync = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        const auto now = std::chrono::steady_clock::now();
        if (now - last_sync >= std::chrono::milliseconds(250)) {
            fsync(fileno(log_file));
            last_sync = now;
        }
#endif
    }
}
#endif

// For a hang report: whether a thread holds the log's lock right now
bool rt_log_busy() {
    const bool got = log_mutex.try_lock();
    if (got) log_mutex.unlock();
    return !got;
}

void rt_fatal(const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
#ifdef __WIIU__
    rt_log("FATAL: %s", msg);
#else
    {
        std::lock_guard<std::mutex> lk(log_mutex);
#ifdef LOG_THREAD
        {
            std::lock_guard<std::mutex> q(log_q_mutex);
            ring_to_queue("a FATAL");  // (crashes only: the lines kept in memory)
        }
        log_drain(false);  // (the lines before it first)
#endif
        fprintf(stderr, "FATAL: %s", msg);
        fflush(stderr);
        if (log_file) {
            fprintf(log_file, "%6llu FATAL: %s", (unsigned long long)g_frame, msg);
            fflush(log_file);
#ifdef LOG_THREAD
            fsync(fileno(log_file));
#endif
        }
    }
#endif
    watch_report();  // (RECOMP_WATCH) who touched the watched page before the failure
    if (g_fatal_hook) g_fatal_hook(msg);
    _exit(1);
}

std::string read_cstr(u32 a, size_t max) {
    std::string s;
    for (size_t i = 0; i < max; i++) {
        char ch = (char)g_mem[gaddr(a + i)];  // (clamped: ldr:ro reads module names through the game's pointers)
        if (!ch) break;
        s += ch;
    }
    return s;
}

namespace mem {
static u32 hle_next = HLE_BASE;

void init() {
#ifdef __WIIU__
    // The old-3DS address map fits under 0x20000000, so a flat 512 MB block stands in for the 64-bit hosts' 4 GiB reservation.
    g_mem = (u8 *)MEMAllocFromDefaultHeapEx(0x20010000, 0x10000);
    if (!g_mem) FATAL("cannot allocate guest memory\n");
    memset(g_mem, 0, 0x20010000);
    return;
#endif
#ifdef __SWITCH__
    // No lazily committed reservations on the Switch: the old-3DS map fits under 0x20000000, so a flat 512 MB block, as on the Wii U.
    // An application (title takeover) has about 3.2 GB; the album applet's ~440 MB can't hold it (port/switch/frontend_switch.cpp checks).
    g_mem = (u8 *)memalign(0x10000, 0x20010000);
    if (!g_mem) FATAL("cannot allocate guest memory (start the game from a title, not the album: hold R while opening one)\n");
    memset(g_mem, 0, 0x20010000);
    return;
#endif
    // 4 GiB for the guest address space plus a guard so unaligned accesses at the top stay mapped
    size_t size = (1ull << 32) + 0x10000;
#if !defined(__WIIU__) && !defined(__SWITCH__)
    void *p = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
        FATAL(TARGET_OS_IOS ? "cannot reserve guest memory (an iPhone or iPad needs the app signed with the Extended "
                              "Virtual Addressing capability)\n"
                            : "cannot reserve guest memory\n");
    g_mem = (u8 *)p;
#endif
}

u32 paddr_to_vaddr(u32 pa) {
    if (pa >= FCRAM_PADDR && pa < FCRAM_PADDR + LINEAR_SIZE) return pa - FCRAM_PADDR + LINEAR_BASE;
    if (pa >= VRAM_PADDR && pa < VRAM_PADDR + VRAM_SIZE) return pa - VRAM_PADDR + VRAM_BASE;
    if (pa >= DSP_PADDR && pa < DSP_PADDR + DSP_SIZE) return pa - DSP_PADDR + DSP_BASE;
    return 0;
}

u8 *paddr_ptr(u32 pa) {
    u32 va = paddr_to_vaddr(pa);
    return va ? g_mem + va : nullptr;
}

u32 vaddr_to_paddr(u32 va) {
    if (va >= LINEAR_BASE && va < LINEAR_BASE + LINEAR_SIZE) return va - LINEAR_BASE + FCRAM_PADDR;
    if (va >= VRAM_BASE && va < VRAM_BASE + VRAM_SIZE) return va - VRAM_BASE + VRAM_PADDR;
    if (va >= DSP_BASE && va < DSP_BASE + DSP_SIZE) return va - DSP_BASE + DSP_PADDR;
    return 0;
}

u32 hle_alloc(u32 size, u32 align) {
    u32 a = (hle_next + align - 1) & ~(align - 1);
    hle_next = a + ((size + 0xFFF) & ~0xFFFu);
    if (hle_next > HLE_BASE + HLE_SIZE) FATAL("HLE memory exhausted\n");
    memset(g_mem + a, 0, size);
    return a;
}

#ifdef __WIIU__
// The block is 512 MB of real memory whatever the game maps of it, and what the title's heap had left held every texture, every guest thread's
// stack and the shader compiler. With that full, a 4 MB texture or one more thread ended the game: "out of memory for a 4194304 byte texture"
// in game M7 and "no memory for a guest thread" in game P (two testers' consoles, 2026-11-11 and 12). Between the end of its
// program and 0x08000000, where its heap starts, a game can map nothing on a 3DS but its modules (kernel.cpp leaves their region out for a
// game that has any), and kernel.cpp lets it map nothing here: that stretch, about 100 MB of the block, is a heap for the host's largest needs.
static MEMHeapHandle lent_heap;
static u32 lent_from, lent_to;

void lend(u32 from, u32 to) {
    if (lent_heap || to < from + (8 << 20)) return;
    lent_heap = MEMCreateExpHeapEx(g_mem + from, to - from, MEM_HEAP_FLAG_USE_LOCK);  // the GPU's thread and the game's threads both ask
    if (lent_heap) lent_from = from, lent_to = to;
}

bool lent(u32 addr, u32 size) { return lent_heap && addr < lent_to && addr + size > lent_from; }

void *host_alloc(u32 align, u32 size) {
    void *p = lent_heap ? MEMAllocFromExpHeapEx(lent_heap, size, (int)align) : nullptr;
    return p ? p : memalign(align, size);
}

void host_free(void *p) {
    if (lent_heap && (u8 *)p >= g_mem + lent_from && (u8 *)p < g_mem + lent_to) MEMFreeToExpHeap(lent_heap, p);
    else free(p);
}
#endif
}  // namespace mem

// ---------------------------------------------------------------- dispatch
#ifdef RECOMP_MODULES  // several games in one app: the chosen game's module gives its table (set_game_code)
static const GuestEntry *guest_entries;
static u32 guest_entry_count;
void set_game_code(const GuestEntry *entries, u32 count) {
    guest_entries = entries;
    guest_entry_count = count;
}
#else
extern "C" const GuestEntry guest_entries[];
extern "C" const u32 guest_entry_count;
#endif

const GuestEntry *guest_table(u32 &count) { return count = guest_entry_count, guest_entries; }

const GuestEntry *dispatch_lookup(u32 addr) {
    u32 lo = 0, hi = guest_entry_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (guest_entries[mid].addr < addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < guest_entry_count && guest_entries[lo].addr == addr) return &guest_entries[lo];
    return nullptr;
}

u32 function_start(u32 addr) {  // (entries are sorted; a function's own start has entry 0)
    u32 lo = 0, hi = guest_entry_count;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (guest_entries[mid].addr <= addr) lo = mid + 1;
        else hi = mid;
    }
    while (lo > 0 && guest_entries[lo - 1].entry != 0) lo--;
    return lo > 0 ? guest_entries[lo - 1].addr & ~1u : 0;
}

#define DCACHE 8192
#ifdef __WIIU__  // no thread-local storage in an RPX; shared is safe, as one guest thread runs at a time
static struct { u32 addr; const GuestEntry *e; } dcache[DCACHE];
#else
static thread_local struct { u32 addr; const GuestEntry *e; } dcache[DCACHE];
#endif

static const GuestEntry *lazy_lookup(u32 addr);

u64 rt_lookups, rt_lookup_misses;  // for kstats_report

static const GuestEntry *lookup_cached(u32 addr) {
    rt_lookups++;
    auto &slot = dcache[(addr >> 2) & (DCACHE - 1)];
    if (slot.e && slot.addr == addr) return slot.e;
    rt_lookup_misses++;
    static u32 pretend_missing = getenv("RECOMP_TEST_LAZY") ? (u32)strtoul(getenv("RECOMP_TEST_LAZY"), nullptr, 16) : 0;
    // (a test of the interpreter where there is no environment: up to 8 addresses, one a line, in the save folder's
    // interp_test.txt, are taken for missing)
    static u32 pretend[8], pretend_n = [] {
        u32 n = 0;
        if (FILE *f = fopen((kernel::save_root() + "/interp_test.txt").c_str(), "r")) {
            char line[64];
            while (n < 8 && fgets(line, sizeof line, f))
                if (const u32 a = (u32)strtoul(line, nullptr, 16)) pretend[n++] = a;
            fclose(f);
        }
        return n;
    }();
    bool pretended = addr == pretend_missing;
    for (u32 i = 0; i < pretend_n; i++) pretended |= pretend[i] == addr;
    const GuestEntry *e = pretended ? nullptr : dispatch_lookup(addr);
    if (!e && !(addr & 1) && !pretended) e = dispatch_lookup(addr | 1);  // a Thumb target reached without bit 0
    if (!e) e = lazy_lookup(addr);
    slot.addr = addr;
    slot.e = e;
    return e;
}

// ---- lazy recompilation: code the static analysis missed is recompiled into a dylib on first use
static std::mutex lazy_m;
static std::map<u32, GuestEntry> lazy_map;

static const GuestEntry *lazy_lookup(u32 addr) {
    std::lock_guard<std::mutex> lk(lazy_m);
    auto it = lazy_map.find(addr);
    return it == lazy_map.end() ? nullptr : &it->second;
}

static bool lazy_compile(u32 addr) {
#if defined(_WIN32) && !defined(RECOMP_MODULES)
    // tools/win/build3ds.py leaves this in the run's folder: it makes lazy/lazy_<address>.dll there, built against the program's own exports
    char hexaddr[16], dll[64];
    snprintf(hexaddr, sizeof hexaddr, "%x", addr);
    snprintf(dll, sizeof dll, "lazy\\lazy_%x.dll", addr);
    LOG("[lazy] recompiling missing code at %08x\n", addr);
    if (system((std::string(".\\lazy.cmd ") + hexaddr).c_str()) != 0) return false;
    void *h = dlopen(dll, RTLD_NOW);
    if (!h) {
        LOG("[lazy] dlopen: %s\n", dlerror());
        return false;
    }
    auto ents = (const GuestEntry *)dlsym(h, "guest_lazy_entries");
    auto count = (const u32 *)dlsym(h, "guest_lazy_count");
    if (!ents || !count) return false;
    std::lock_guard<std::mutex> lk(lazy_m);
    for (u32 i = 0; i < *count; i++) lazy_map[ents[i].addr] = ents[i];
    return true;
#elif defined(RECOMP_SOURCE_DIR) && !TARGET_OS_IOS && !defined(RECOMP_MODULES)  // (iOS has no compiler to run)
    std::string root = RECOMP_SOURCE_DIR;
    std::string game = RECOMP_GAME;
    char gamedir[4096];
    if (!realpath(g_game.dir.c_str(), gamedir)) return false;
    char base[256];
    snprintf(base, sizeof base, "%s/build/lazy/lazy_%08x", root.c_str(), addr);
    char hexaddr[16];
    snprintf(hexaddr, sizeof hexaddr, "%x", addr);
    std::string cmd = "mkdir -p '" + root + "/build/lazy' && cd '" + root + "' && $( [ -x .venv/bin/python ] && echo .venv/bin/python || echo python3 ) -m tools.recomp.gen '" +
                      gamedir + "' generated/" + game + " --lazy " + hexaddr + " --lazy-out " + base +
                      ".c > /dev/null && clang -O1 -w -ffp-contract=off -fno-strict-aliasing -shared -fPIC "
                      "-undefined dynamic_lookup -Iruntime -Igenerated/" + game + " " + base + ".c -o " + base + ".dylib";
    LOG("[lazy] recompiling missing code at %08x\n", addr);
    if (system(cmd.c_str()) != 0) return false;
    void *h = dlopen((std::string(base) + ".dylib").c_str(), RTLD_NOW);
    if (!h) {
        LOG("[lazy] dlopen: %s\n", dlerror());
        return false;
    }
    auto ents = (const GuestEntry *)dlsym(h, "guest_lazy_entries");
    auto count = (const u32 *)dlsym(h, "guest_lazy_count");
    if (!ents || !count) return false;
    std::lock_guard<std::mutex> lk(lazy_m);
    for (u32 i = 0; i < *count; i++) lazy_map[ents[i].addr] = ents[i];
    return true;
#else
    (void)addr;
    return false;
#endif
}

// The last jumps this thread made through rt_dispatch, printed when one of them finds no code: a jump to 0 says only where the last
// call was made (lr), not which function loaded 0 into pc nor which dispatch loop ran it. game Z1 with the single-screen mod stopped
// on "jump to 00000000 (lr=0031bb90)" after 200 frames, and the function that returned to 0 could only be guessed (2026-12-08).
// `from` is the host address rt_dispatch was called from: with rt_dispatch's own address, printed first, the linker's map names the
// generated function whose loop made the jump. `entry` is not 0 when the jump resumed a function at one of its return points.
constexpr int kDispatchLog = 24;
static thread_local struct { u32 pc, lr, sp, r0, entry; void *from; } dispatch_log[kDispatchLog];
static thread_local u32 dispatch_log_n;

static void dispatch_log_print() {
    LOG("[dispatch] last jumps of this thread, oldest first (rt_dispatch is at %p)\n", (void *)&rt_dispatch);
    const u32 n = dispatch_log_n < (u32)kDispatchLog ? dispatch_log_n : (u32)kDispatchLog;
    for (u32 i = dispatch_log_n - n; i != dispatch_log_n; i++) {
        const auto &d = dispatch_log[i % kDispatchLog];
        LOG("[dispatch] #%u pc=%08x entry=%u lr=%08x sp=%08x r0=%08x from=%p\n", i, d.pc, d.entry, d.lr, d.sp, d.r0, d.from);
    }
}

// What the registers point at, printed with a jump that finds no code: "jump to 00000000" from a virtual call says which object
// had no function in its table, not whether that object was already destroyed (its table is its base class's by then) or its
// memory was cleared. A kart racer stopped that way while a scene's heap was taken down, and its log could not tell the two apart
// (console, 2026-12-10). r4 to r11 can be older than the game's own in code that keeps them in host registers across a call.
// Only runs when the game is about to stop: nothing of it is on the way of a jump that finds its code.
static void dump_words(const char *what, u32 addr, u32 words) {
    addr &= ~3u;
    if (addr < mem::CODE_BASE || !kernel::guest_readable(addr, words * 4)) return;
    for (u32 i = 0; i < words; i += 8) {
        char line[160];
        int n = snprintf(line, sizeof line, "[crash] %s %08x:", what, addr + i * 4);
        for (u32 k = i; k < words && k < i + 8; k++) n += snprintf(line + n, sizeof line - n, " %08x", r32(addr + k * 4));
        LOG("%s\n", line);
    }
}

static void crash_dump(CPU *c) {
    LOG("[crash] r0-r15 %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n", c->r[0], c->r[1], c->r[2],
        c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->r[8], c->r[9], c->r[10], c->r[11], c->r[12], c->r[13], c->r[14], c->pc);
    for (int i = 0; i <= 12; i++) {
        const u32 a = c->r[i] & ~3u;
        bool seen = false;
        for (int k = 0; k < i; k++) seen |= (c->r[k] & ~3u) == a;
        if (seen || a < mem::CODE_BASE || !kernel::guest_readable(a, 64)) continue;
        char what[40];
        snprintf(what, sizeof what, "r%d points at", i);
        // (from 96 bytes before it: the object that owns what a register points at is often the block just before)
        dump_words(what, kernel::guest_readable(a - 96, 96) ? a - 96 : a, 56);
        // an object's first word is its table of functions: the table itself, and the object each pointer in r0's first words leads to
        const u32 first = r32(a);
        if (first >= mem::CODE_BASE && first != a) {
            snprintf(what, sizeof what, "r%d's first word points at", i);
            dump_words(what, first, 8);
        }
    }
    dump_words("the stack", c->r[13], 96);
    const u32 lr = c->r[14] & ~3u;
    if (lr >= mem::CODE_BASE + 32) dump_words("the code before lr", lr - 32, 12);
}

// ---- the interpreter (interp.cpp), for code the recompiler never found
// A game that reached such code stopped there ("no recompiled code at ..."), and the address went to missing_functions.txt for
// the next build. It still goes there, and to the log, but the game goes on: the function is interpreted, an instruction at a
// time, and what it calls runs as fast as ever. Only code in the program's text or in a module's slot: a jump into data or to
// nowhere stops the game as before.
extern "C" int rt_interp_step(CPU *c, u32 pc, u32 *next, u32 *aux);
namespace kernel { bool ro_code_at(u32 addr); }  // (services.h's: an address in a CRO module's slot)
enum { INTERP_OP, INTERP_JUMP, INTERP_CALL, INTERP_BRANCH, INTERP_SVC, INTERP_UNDEFINED };
static std::mutex interp_m;
static std::vector<u32> interp_resumes;  // where an interpreted function goes on after a call that came back another way
static std::atomic<u64> interp_steps{0}, interp_told{1000000};

static bool interpretable(u32 addr) {
    const u32 a = addr & ~1u;
    if (a >= g_game.text_addr && a - g_game.text_addr < g_game.text_size) return true;
    // (and the rest of the text's last page, where a code patch may have put its own code: loaded with the text)
    if (g_game.ro_addr > g_game.text_addr && a >= g_game.text_addr && a - g_game.text_addr < ((g_game.text_size + 0xFFFu) & ~0xFFFu) &&
        a < g_game.ro_addr)
        return true;
    return kernel::ro_code_at(a);
}

static const GuestEntry *lookup_cached(u32 addr);
static void interp_run(CPU *c, u32) {
    // (a program that switches stacks is all translated to bring every register up to date at each call: return points all over it)
    static const bool all_safe = [] {
        u32 points = 0;
        for (u32 k = 0; k < guest_entry_count; k++) points += guest_entries[k].entry != 0;
        return points > guest_entry_count / 2;
    }();
    const u32 lr0 = c->r[14];
    u32 pc = c->pc;
    u64 steps = 0;
    const auto leave = [&] {
        const u64 all = interp_steps.fetch_add(steps) + steps;
        u64 mark = interp_told.load();
        if (all >= mark && interp_told.compare_exchange_strong(mark, mark * 10))
            LOG("[interp] %llu instructions interpreted so far (code the build doesn't have: see missing_functions.txt)\n", (unsigned long long)all);
    };
    for (;;) {
        u32 next = 0, aux = 0;
        const int kind = rt_interp_step(c, pc, &next, &aux);
        steps++;
        switch (kind) {
        case INTERP_OP:
            pc = next;
            break;
        case INTERP_BRANCH:
        case INTERP_JUMP: {
            // (a loop gives way to a thread an interrupt readied, as the generated code's loops do)
            if (kind == INTERP_BRANCH && (next & ~1u) <= (pc & ~1u) && __builtin_expect(rt_preempt_flag, 0)) {
                c->pc = next;
                rt_preempt(c);
            }
            c->pc = next;
            if (kind == INTERP_JUMP && next == lr0) return leave();  // the function's return
            const GuestEntry *e = lookup_cached(next);
            if ((!e || e->fn == interp_run) && interpretable(next)) {
                pc = next;  // more of the code that is missing
                break;
            }
            leave();
            rt_dispatch(c, 0);  // into recompiled code, as its tail (or what the dispatcher makes of the address)
            return;
        }
        case INTERP_CALL: {
            // Recompiled code that follows the calling convention keeps r4-r11 and sp in its own variables and leaves stale ones in c->r
            // (gen.py's KEEP), and everything here is read from c->r: they are put back. It shows by its sp, which a function that leaves
            // the others stale has lowered; one that keeps to no convention brings all of them up to date, and what it hands back stays.
            // A game of 2012 reached a function only a table without padding pointed at, and it returned to a float (2026-12-20).
            u32 kept[10];
            memcpy(kept, c->r + 4, sizeof kept);  // (r4 to r13)
            c->pc = next;
            rt_dispatch(c, 0);
            if (c->pc == aux && c->r[13] != kept[9] && !all_safe) {
                const u32 r12 = c->r[12];
                memcpy(c->r + 4, kept, sizeof kept), c->r[12] = r12;
            }
            if (__builtin_expect(c->pc != aux, 0)) {
                // (as the generated code: the call went somewhere else. If it comes back here later, that is no new function)
                std::lock_guard<std::mutex> lk(interp_m);
                if (std::find(interp_resumes.begin(), interp_resumes.end(), aux) == interp_resumes.end()) interp_resumes.push_back(aux);
                return leave();
            }
            pc = aux;
            break;
        }
        case INTERP_SVC:
            c->pc = next & ~1u;
            rt_svc(c, aux);
            pc = next;
            break;
        default:
            leave();
            rt_undefined(c, pc, aux);
            return;
        }
    }
}

static const GuestEntry *dispatch_miss(CPU *c) {
    u32 addr = c->pc;
    if (auto e = lazy_lookup(addr)) return e;
    if (interpretable(addr)) {
        bool resume;
        {
            std::lock_guard<std::mutex> lk(interp_m);
            resume = std::find(interp_resumes.begin(), interp_resumes.end(), addr) != interp_resumes.end();
        }
        if (resume) {
            std::lock_guard<std::mutex> lk(lazy_m);
            return &(lazy_map[addr] = GuestEntry{addr, interp_run, 0});
        }
    }
    // in the game's own folder (the next build reads it from there), and in the shared one older tools read. Only a place in the
    // game's code: a jump to 0 or into data (a function pointer that held something else) has nothing for the next build to add
    const std::string own = kernel::save_root() + "/missing_functions.txt";
    const bool in_code = interpretable(addr);
    for (const std::string &path : {own, g_save_base + "/missing_functions.txt"}) {
        if (!in_code) break;
        if (FILE *f = fopen(path.c_str(), "a")) {
            fprintf(f, "0x%08x\n", addr);
            fclose(f);
        }
    }
    LOG("[lazy] no code at %08x (lr=%08x)%s\n", addr, c->r[14], in_code ? "" : ", outside the game's code");
    dispatch_log_print();
    if (!in_code) crash_dump(c);
    if (addr < mem::CODE_BASE)  // a null (or near-null) function pointer: nothing to recompile
        FATAL("jump to %08x (lr=%08x sp=%08x r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x)\n", addr, c->r[14], c->r[13],
              c->r[0], c->r[1], c->r[2], c->r[3], c->r[4]);
    if (lazy_compile(addr) || ((addr & 1) && lazy_compile(addr & ~1u))) {
        if (auto e = lazy_lookup(addr)) return e;
    }
    if (interpretable(addr)) {
        LOG("[interp] no recompiled code at %08x (lr=%08x): interpreted from now on, slowly; added to %s for the next build\n", addr,
            c->r[14], own.c_str());
        rt_log_sync();
        std::lock_guard<std::mutex> lk(lazy_m);
        return &(lazy_map[addr] = GuestEntry{addr, interp_run, 0});
    }
    FATAL("no recompiled code at 0x%08x (lr=%08x sp=%08x r0-r12 %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x); added to %s\n",
          addr, c->r[14], c->r[13], c->r[0], c->r[1], c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->r[8], c->r[9], c->r[10], c->r[11], c->r[12],
          in_code ? own.c_str() : "nothing (not the game's code)");
}

// gen.py's RECOMP_PROBE: the generated code calls this at each instruction asked for. Its registers go to the log the first time at
// each place and then whenever r0-r7 differ from the last line there (12 lines a place at most), and a line at each power of two of
// the count: a branch first taken, or taken with other values, shows when it happens (any thread; 1024 places at most)
extern "C" void rt_probe(CPU *c, u32 addr) {
    static std::mutex m;
    static u32 where[1024], count[1024], lines[1024], last[1024][8], places;
    std::lock_guard<std::mutex> lk(m);
    u32 k = 0;
    while (k < places && where[k] != addr) k++;
    if (k == places) {
        if (places == 1024) return;
        where[places++] = addr;
    }
    const u32 n = ++count[k];
    if (lines[k] < 12 && (n == 1 || memcmp(last[k], c->r, sizeof last[k]))) {
        memcpy(last[k], c->r, sizeof last[k]);
        lines[k]++;
        LOG("[probe] %08x #%u r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x lr=%08x\n", addr, n, c->r[0], c->r[1],
            c->r[2], c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->r[14]);
    } else if ((n & (n - 1)) == 0 && n >= 64) {
        LOG("[probe] %08x reached %u times\n", addr, n);
    }
}

static int trace_left = -1;
static void trace(CPU *c, const char *why) {
    if (trace_left < 0) {
        const char *t = getenv("RECOMP_TRACE");
        trace_left = t ? atoi(t) : 0;
    }
    if (trace_left > 0) {
        trace_left--;
        LOG("[trace] %s %08x r0=%08x r1=%08x r4=%08x r5=%08x sp=%08x lr=%08x\n", why, c->pc, c->r[0], c->r[1], c->r[4],
            c->r[5], c->r[13], c->r[14]);
    }
}

constexpr int kHooks = 4;
static struct {
    u32 addr;
    void (*fn)(CPU *);
} hooks[kHooks];
static std::atomic<int> hook_count;
constexpr u32 CALL_RETURN = 0xFFFF0004u;  // where rt_guest_call's function returns to

void rt_add_dispatch_hook(u32 addr, void (*hook)(CPU *c)) {
    const int n = hook_count;
    if (n == kHooks) FATAL("more than %d dispatch hooks\n", kHooks);
    hooks[n] = {addr, hook};
    hook_count = n + 1;  // (published once the entry is in)
}

u32 rt_guest_call(CPU *c, u32 fn, u32 a0, u32 a1, u32 a2, u32 a3) {
    const CPU saved = *c;
    c->r[0] = a0, c->r[1] = a1, c->r[2] = a2, c->r[3] = a3;
    c->r[14] = CALL_RETURN;
    c->pc = fn;
    while (c->pc != CALL_RETURN) {
        const GuestEntry *e = lookup_cached(c->pc);
        if (!e) e = dispatch_miss(c);
        e->fn(c, e->entry);
    }
    const u32 r = c->r[0];
    *c = saved;
    return r;
}

// ---- the game's own setjmp / longjmp
// A game's longjmp puts the registers back and jumps to where its setjmp returned. Here that jump reached the dispatcher from deep
// inside the calls made since, and the code after the setjmp ran again as a new call on top of them. That can't work in fast code:
// the function that called setjmp and every caller above it keep their saved registers and stack pointer in C locals, and those
// were in frames the jump never went back to (a fighting game stopped entering its fights: a jump to a data address, 2026-12-05).
// So the generated code calls the rest of the function that called setjmp through rt_jmp_tail (gen.py), which marks the place with
// the host's setjmp; when the dispatcher is asked for that return address with that stack pointer, it is the game's longjmp, and
// the host's longjmp goes back to the mark: the C frames in between are dropped, the callers above are as they were.
// A jump back to a function that has already returned (coroutines that copy their stack) finds no mark and goes the old way.
struct JumpMark {
    CPU *c;
    u32 pc, sp, lr0;
    jmp_buf env;
};
constexpr int kJumpMarks = 16;
#ifdef __WIIU__  // (no thread-local storage there; one guest thread runs at a time, and a mark names its thread's CPU)
static JumpMark jump_marks[kJumpMarks];
static int jump_mark_count;
#else
static thread_local JumpMark jump_marks[kJumpMarks];
static thread_local int jump_mark_count;
#endif

extern "C" void rt_jmp_tail(CPU *c, GuestFn rest) {
    if (jump_mark_count == kJumpMarks) {  // (deeper than any game has gone: this one's jump back goes the old way)
        rt_log("[jmp] more than %d setjmp frames at once (%08x)\n", kJumpMarks, c->pc);
        rest(c, 0x80000000u);
        return;
    }
    const int at = jump_mark_count;
    JumpMark *const m = &jump_marks[at];
    m->c = c, m->pc = c->pc, m->sp = c->r[13], m->lr0 = c->pad;
    setjmp(m->env);  // the game's longjmp comes back here from the dispatcher (jump_back), the registers put back by the game
    for (;;) {
        jump_mark_count = at + 1;  // (the marks of the frames a jump dropped go with them)
        c->pad = m->lr0;
        rest(c, 0x80000000u);
        // Returned to the caller, or the game's longjmp seen another way: fast code leaves a call that came back somewhere else by
        // returning itself, so the calls since the setjmp may all have returned up to here without the dispatcher being asked.
        if (c->pc != m->pc || c->r[13] != m->sp) break;
        static std::atomic<int> said;
        if (said < 8 && said.fetch_add(1) < 8) rt_log("[jmp] the game's longjmp to %08x (sp %08x, value %u), by returns\n", m->pc, m->sp, c->r[0]);
    }
    jump_mark_count = at;
}

static void jump_back(CPU *c) {
    for (int i = jump_mark_count - 1; i >= 0; i--) {
        JumpMark &m = jump_marks[i];
        if (m.c == c && m.pc == c->pc && m.sp == c->r[13]) {
            static std::atomic<int> said;
            if (said < 8 && said.fetch_add(1) < 8) rt_log("[jmp] the game's longjmp to %08x (sp %08x, value %u): back to its setjmp's frame\n", m.pc, m.sp, c->r[0]);
            longjmp(m.env, 1);
        }
    }
}

extern "C" void rt_dispatch(CPU *c, u32) {
    trace(c, "dispatch");
    if (__builtin_expect(jump_mark_count, 0)) jump_back(c);
    if (const int n = hook_count.load(std::memory_order_acquire); __builtin_expect(n, 0))
        for (int i = 0; i < n; i++)
            if (c->pc == hooks[i].addr) hooks[i].fn(c);
    if (__builtin_expect(c->pc == CALL_RETURN, 0)) return;  // (an indirect return from rt_guest_call's function)
    const GuestEntry *e = lookup_cached(c->pc);
    {
        auto &d = dispatch_log[dispatch_log_n++ % kDispatchLog];
        d = {c->pc, c->r[14], c->r[13], c->r[0], e ? e->entry : 0, __builtin_return_address(0)};
    }
    if (__builtin_expect(!e, 0)) {
        if (c->pc == EXIT_MAGIC) return;
        e = dispatch_miss(c);
    }
    e->fn(c, e->entry);
}

void run_guest(CPU *c) {
    jump_mark_count = 0;
    while (c->pc != EXIT_MAGIC) {
        trace(c, "top");
        const GuestEntry *e = lookup_cached(c->pc);
        if (!e) e = dispatch_miss(c);
        e->fn(c, e->entry);
    }
}

// Debugging: generated C with logging inserted by hand (tools/dbg_inject.py) can't call rt_log, which is C++.
extern "C" void rt_debug_log(const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    kernel::Thread *t = kernel::current_thread();
    rt_log("[t%u] %s", t ? t->id : 0, buf);
}

extern "C" void rt_undefined(CPU *c, u32 addr, u32 word) {
    FATAL("undefined instruction %08x at %08x (lr=%08x)\n", word, addr, c->r[14]);
}
