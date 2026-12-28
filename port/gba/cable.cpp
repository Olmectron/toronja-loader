// The link cable and what waits for a program at its end (cable.h)
#include "cable.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

namespace gbx {

// ---------------------------------------------------------------- the consoles' turns
void Cable::add(Gba *m) { m->cable = this, m->cable_id = (u32)n, zero[n] = gba_now(*m) - at, a[n++] = m; }
void Cable::add(Gb *m) { m->cable = this, m->cable_id = (u32)n, zero[n] = gb_now(*m) - at, b[n++] = m; }
void Cable::clear() {
    for (int i = 0; i < n; i++) {
        if (a[i]) a[i]->cable = nullptr, a[i]->cable_id = 0, a[i] = nullptr;
        if (b[i]) b[i]->cable = nullptr, b[i]->cable_id = 0, b[i] = nullptr;
    }
    n = 0, at = 0, moved = 0;
    for (Act &x : act) x = Act();
    memset(said, 0, sizeof said);
    set++;
}

static inline u32 rcnt(const Gba &g) { return ld<u16>(g.s.io + 0x134); }
static inline u32 siocnt(const Gba &g) { return ld<u16>(g.s.io + 0x128); }
static inline bool wired(const Gba &g) { return !(rcnt(g) & 0x8000); }       // (the serial port, not its lines one by one)
static inline u32 kind_of(const Gba &g) { return siocnt(g) >> 12 & 3; }      // 0 eight bits, 1 thirty-two, 2 several consoles, 3 UART
static inline bool in_multi(const Gba &g) { return wired(g) && kind_of(g) == 2; }
static u32 normal_time(u32 cnt) { return (cnt >> 12 & 1 ? 32 : 8) * (cnt & 2 ? 8 : 64); }

// How long one may run ahead of the others: less than the shortest transfer they may begin. At every turn's end each waits for the slowest,
// so the longer the better: with two Advances a third of the time went in 274 of them a frame.
u64 Cable::stretch() const {
    u64 t = 1024;
    constexpr u64 k_long = 4096;
    if (n < 2) return ~0ull >> 1;
    if (!advance()) {
        for (int i = 0; i < n; i++)
            if (b[i]->cgb && (b[i]->s.io[2] & 2)) t = 96;
        return t;
    }
    bool several = true;
    for (int i = 0; i < n; i++) several &= in_multi(*a[i]);
    if (several) return k_long;  // (the shortest of these takes 5443: two consoles, 115200 bits a second)
    if (at - moved >= k_gba_frame) t = k_long;  // (nobody has touched the port for a frame)
    for (int i = 0; i < n; i++) {
        const Gba &g = *a[i];
        if (!wired(g)) t = std::min<u64>(t, rcnt(g) & 0x4000 ? 1024 : (rcnt(g) & 0xf0) ? 256 : t);
        else if (kind_of(g) < 2 && (siocnt(g) & 0x81)) t = std::min<u64>(t, normal_time(siocnt(g)) / 2);
    }
    return t;
}
static inline void rest() {
#ifdef __aarch64__
    asm volatile("yield");
#elif defined __x86_64__
    asm volatile("pause");
#endif
}
// The threads that help. They sleep between frames; within one they wait for each turn awake, as it's a few microseconds
struct Crew {
    std::vector<std::thread> t;
    std::mutex mu;
    std::condition_variable cv;
    Cable *work = nullptr;
    u32 frame = 0, busy = 0;
    bool quit = false;
    std::atomic<u32> turn{0}, done{0};  // turn: how many have begun; its last one ends the frame (`over`)
    std::atomic<bool> over{false};
    std::atomic<int> next{0};           // the machines past one a thread: whoever is done first takes them

    void body(int me, void (*begin)(int)) {
        if (begin) begin(me);
        for (u32 seen = 0;;) {
            u32 last;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&] { return quit || frame != seen; });
                if (quit) return;
                seen = frame, last = first;
            }
#ifdef __aarch64__
            asm volatile("isb");  // (code another core wrote)
#endif
            for (;;) {
                for (u32 k = 0; turn.load(std::memory_order_acquire) == last; k++) k < 20000 ? rest() : std::this_thread::yield();
                last++;
                if (over.load(std::memory_order_relaxed)) break;
                work->turn(me, (int)t.size() + 1);
                done.fetch_add(1, std::memory_order_release);
            }
            done.fetch_add(1, std::memory_order_release);
        }
    }
    u32 first = 0;
    void begin(Cable *c) {
        {
            std::lock_guard<std::mutex> lk(mu);
            work = c, over = false, first = turn, frame++;
        }
        cv.notify_all();
    }
    void one(bool last) {
        done.store(0, std::memory_order_relaxed), over.store(last, std::memory_order_relaxed), next.store((int)t.size() + 1, std::memory_order_relaxed);
        turn.fetch_add(1, std::memory_order_release);
        if (!last) work->turn(0, (int)t.size() + 1);
        for (u32 k = 0; done.load(std::memory_order_acquire) != t.size(); k++) k < 20000 ? rest() : std::this_thread::yield();
    }
    void stop() {
        {
            std::lock_guard<std::mutex> lk(mu);
            quit = true;
        }
        cv.notify_all();
        for (std::thread &x : t) x.join();
        t.clear(), quit = false, frame = 0;
    }
    ~Crew() { stop(); }
};
static Crew crew;
void cable_threads(int n, void (*begin)(int)) {
    if ((size_t)n == crew.t.size() + 1) return;
    crew.stop();
    for (int i = 1; i < n; i++) crew.t.emplace_back([i, begin] { crew.body(i, begin); });
}

void Cable::turn(int which, int of) {
    const auto go = [&](int i) {
        // (code is written again where other was, and a processor's core may have kept that: the Switch 1's tell each other, not the Switch 2's)
        if (which < 4 && known[which][i] != set) known[which][i] = set, a[i] ? rec_gba_here(*a[i]) : rec_gb_here(*b[i]);
        a[i] ? gba_run_to(*a[i], zero[i] + at) : gb_run_to(*b[i], zero[i] + at);
    };
#ifdef __SWITCH2__
    const bool any = false;  // (there code can be run only by the thread that had it published: always the same one for each)
#else
    const bool any = of > 1;
#endif
    if (!any) {
        for (int i = which; i < n; i += of) go(i);
        return;
    }
    if (which < n) go(which);
    for (int i; (i = crew.next.fetch_add(1, std::memory_order_relaxed)) < n;) {
#ifdef __aarch64__
        asm volatile("isb");
#endif
        go(i);
    }
}
void Cable::run(u64 to) {
    bool alone = crew.t.empty() || n < 2;
    for (int i = 0; i < n && advance(); i++) alone |= a[i]->s.boot != 0;  // (the one with the program writes in its memory)
    if (alone != was_alone) was_alone = alone, set++;
    if (!alone) crew.begin(this);
    while (at < to) {
        for (int i = 0; i < n && advance(); i++) {
            const u16 lines = ld<u16>(a[i]->s.io + 0x134), cnt = ld<u16>(a[i]->s.io + 0x128);
            if (lines != seen_lines[i] || cnt != seen_cnt[i]) seen_lines[i] = lines, seen_cnt[i] = cnt, moved = at;
        }
        at += std::min(stretch(), to - at);
        alone ? turn(0, 1) : crew.one(false);
        across();
    }
    if (!alone) crew.one(true);
}

// ---------------------------------------------------------------- the Advance's port
static u32 so_line(u32 lines, u32 cnt) {  // what one puts on the line the next one hears
    if (!(lines & 0x8000)) return (cnt >> 12 & 3) < 2 ? cnt >> 3 & 1 : 1;
    if (lines & 0x4000) return 1;
    return lines & 0x80 ? lines >> 3 & 1 : 1;
}
static u32 so_line(const Gba &g) { return so_line(rcnt(g), siocnt(g)); }
static bool all_ready(const Gba &g) {
    for (int i = 0; i < g.cable->n; i++)
        if ((u32)i != g.cable_id && ((g.cable->seen_lines[i] & 0x8000) || (g.cable->seen_cnt[i] >> 12 & 3) != 2)) return false;
    return in_multi(g);
}
static u32 si_line(const Gba &g) {
    if (!g.cable || g.cable->n < 2) return 1;
    const u32 i = (g.cable_id + (u32)g.cable->n - 1) % (u32)g.cable->n;
    return so_line(g.cable->seen_lines[i], g.cable->seen_cnt[i]);
}

bool gba_waits(const Gba &g) {
    const u32 lines = rcnt(g), cnt = siocnt(g);
    if (!(g.s.ie & IRQ_SERIAL)) return false;
    if (lines & 0x8000) return (lines & 0xc000) == 0xc000;  // (a GameCube's)
    return (cnt >> 12 & 3) == 2 || (!(cnt & 0x2000) && (cnt & 0x81) == 0x80);
}

u16 serial_read(Gba &g, u32 a) {
    const u16 v = ld<u16>(g.s.io + a);
    if (!g.cable || g.cable->n < 2) return v;
    if (a == 0x128) {
        if (!wired(g)) return v;
        if (kind_of(g) == 2) return (u16)((v & ~0x3c) | (g.cable_id ? 4 : 0) | (all_ready(g) ? 8 : 0) | g.cable_id << 4);
        if (kind_of(g) < 2) return (u16)((v & ~4) | si_line(g) << 2);
        return v;
    }
    // RCNT: the four lines as they are
    if ((v & 0xc000) == 0xc000) return v;
    if (in_multi(g)) return (u16)((v & ~15) | 1 | (all_ready(g) ? 2 : 0) | (g.cable_id ? 4 : 0) | 8);
    if (wired(g)) return (u16)((v & ~15) | 3 | si_line(g) << 2 | so_line(g) << 3);
    u32 lines = 3;  // SC and SD are everyone's: low when anyone holds them low
    for (int i = 0; i < g.cable->n; i++) {
        const u32 r = (u32)i == g.cable_id ? v : g.cable->seen_lines[i];
        if ((r & 0xc000) == 0x8000) lines &= ~(r >> 4 & ~r & 3);
    }
    lines |= (v & 0x40 ? v >> 2 & 1 : si_line(g)) << 2 | (v & 0x80 ? v >> 3 & 1 : 1) << 3;
    return (u16)((v & ~15) | lines);
}
// after a change of ours: the next one's SI may have fallen, and it may want to know
static void si_changed(Gba &g, u32 was) {
    if (g.cable && g.cable->n > 1 && was && !so_line(g)) g.cable->act[g.cable_id].fell = true;
}
void serial_lines(Gba &g, u16 v) {
    const u32 was = so_line(g);
    st<u16>(g.s.io + 0x134, v);
    si_changed(g, was);
}

static void begin(Gba &p, u64 common, u32 kind) {
    GbaState &s = p.s;
    s.link_kind = kind;
    s.serial_at = std::max(common + p.cable->zero[p.cable_id], gba_now(p) + 1);
    st<u16>(s.io + 0x128, (u16)(siocnt(p) | 0x80));
    gba_resched(p);
}
// what a console sends in a transfer of that kind (kind_of)
static u32 sent(const Gba &g, u32 kind) { return kind == 1 ? ld<u32>(g.s.io + 0x120) : ld<u16>(g.s.io + 0x12a) & (kind ? 0xffffu : 0xffu); }
// ours begins now; the others hear of it when the turn ends, or at once, should it be over by then
static void begin_all(Gba &g, u32 kind) {
    Cable &c = *g.cable;
    // several consoles: each sends a start, sixteen bits and a stop, one after another. Else one's clock moves everybody's bits one place on
    static const u32 baud[4] = {9600, 38400, 57600, 115200};
    const u64 now = gba_now(g), over = now - c.zero[g.cable_id] + (kind == 1 ? (u64)c.n * 18 * 16777216 / baud[siocnt(g) & 3] + 200 : normal_time(siocnt(g)));
    c.act[g.cable_id].start = (u8)kind, c.act[g.cable_id].over = over, c.act[g.cable_id].data = sent(g, kind_of(g));
    if (kind == 1) st<u32>(g.s.io + 0x120, ~0u), st<u32>(g.s.io + 0x124, ~0u);
    memset(g.s.link_in, 0xff, sizeof g.s.link_in), g.s.link_word = ~0u;
    if (over <= c.at) g.stop = now;
    begin(g, over, kind);
}
void Cable::across() {
    for (int i = 0; i < n; i++) {
        const Act w = act[i];
        act[i] = Act();
        if (b[i]) {
            Gb *const o = n == 2 ? b[i ^ 1] : nullptr;
            GbState &s = b[i]->s;
            if (!w.start || !o || !s.serial_at || (o->s.io[2] & 0x81) != 0x80 || o->s.serial_at) continue;  // (does it wait for our clock?)
            s.link_in = o->s.io[1], o->s.link_in = s.io[1];
            o->s.serial_at = std::max(w.over + zero[i ^ 1], gb_now(*o) + 1);
            b[i]->port_use |= PORT_PART, o->port_use |= PORT_PART;
            gb_resched(*o);
            continue;
        }
        Gba &g = *a[i];
        for (int k = 0; k < n && w.cut; k++) {
            Gba &p = *a[k];
            if (k == i || !p.s.serial_at || !p.s.link_kind || (p.s.link_kind == 1 && i)) continue;
            p.s.serial_at = 0, p.s.link_kind = 0;
            st<u16>(p.s.io + 0x128, (u16)(siocnt(p) & ~0x80));
            gba_resched(p);
        }
        if (w.start && g.s.serial_at && g.s.link_kind == w.start) {
            const u32 kind = kind_of(g);
            u32 data[4] = {~0u, ~0u, ~0u, ~0u};
            for (int k = 0; k < n; k++) {
                const Gba &p = *a[k];
                if (!wired(p) || kind_of(p) != kind) continue;
                data[k] = k == i ? w.data : sent(p, kind);  // (it may have the next one ready there already)
            }
            // (always the same is nothing said: some games keep the cable going so while each plays alone)
            const u32 part = memcmp(data, said, sizeof data) ? PORT_PART : 0;
            memcpy(said, data, sizeof data);
            for (int k = 0; k < n; k++) {
                Gba &p = *a[k];
                if (k != i && (!wired(p) || kind_of(p) != kind || (w.start == 2 && (siocnt(p) & 0x81) != 0x80))) continue;
                for (int x = 0; x < 4 && w.start == 1; x++) p.s.link_in[x] = (u16)data[x];
                p.s.link_word = data[(k + n - 1) % n];
                if (k == i) continue;
                if (w.start == 1) st<u32>(p.s.io + 0x120, ~0u), st<u32>(p.s.io + 0x124, ~0u);
                begin(p, w.over, w.start), g.port_use |= part, p.port_use |= part;
            }
        }
        if (w.fell && n > 1) {
            Gba &p = *a[(i + 1) % n];
            const u32 r = rcnt(p);
            if ((r & 0xc000) == 0x8000 && !(r & 0x40) && (r & 0x100)) gba_irq(p, IRQ_SERIAL), gba_resched(p);
        }
    }
}

void serial_write(Gba &g, u16 v) {
    GbaState &s = g.s;
    if (v & 0x80) g.port_use |= (v >> 12 & 3) == 2 || (v & 1) ? PORT_SEND : PORT_LISTEN;
    if (!wired(g)) return st<u16>(s.io + 0x128, v);
    const u32 kind = v >> 12 & 3, was_line = so_line(g);
    const bool linked = g.cable && g.cable->n > 1, busy = linked && s.serial_at && s.link_kind;
    if (kind == 2) v = (u16)(v & ~0x7c);  // (what the port itself says: serial_read)
    if (linked) {
        if (busy) {  // (it goes on)
            if (kind == (siocnt(g) >> 12 & 3u) && ((v & 0x80) || (kind == 2 && g.cable_id))) v |= 0x80;
            else s.serial_at = 0, s.link_kind = 0, g.cable->act[g.cable_id].cut = kind != 2 || !g.cable_id, gba_resched(g);  // (cut short)
            st<u16>(s.io + 0x128, v);
            return si_changed(g, was_line);
        }
        if (kind == 2 && g.cable_id) v &= ~0x80;  // (only the first may begin)
        st<u16>(s.io + 0x128, v);
        si_changed(g, was_line);
        if (!(v & 0x80)) return;
        if (kind == 2) begin_all(g, 1);
        else if (kind < 2 && (v & 1)) begin_all(g, 2);
        return;
    }
    st<u16>(s.io + 0x128, v);
    if (!(v & 0x80)) return;
    // no cable: a transfer whose clock is ours ends with every bit high; one that waits for another's clock waits
    if (kind == 2 || (kind < 2 && (v & 1))) {
        s.serial_at = gba_now(g) + (kind == 2 ? 5200 : normal_time(v));
        gba_resched(g);
    }
}

static void boot_multi(Gba &g, u16 word);
void serial_over(Gba &g) {
    GbaState &s = g.s;
    s.serial_at = 0;
    const u32 how = s.link_kind;
    s.link_kind = 0;
    const u16 v = (u16)siocnt(g);
    st<u16>(s.io + 0x128, v & ~0x80);
    if (how == 1) {
        memcpy(s.io + 0x120, s.link_in, 8);
        if (s.boot) return boot_multi(g, s.link_in[0]);
    } else if (how == 2) {
        if (v >> 12 & 1) st<u32>(s.io + 0x120, s.link_word);
        else st<u16>(s.io + 0x12a, s.link_word & 0xff);
    } else if ((v >> 12 & 3) == 2) {
        st<u16>(s.io + 0x120, ld<u16>(s.io + 0x12a)), st<u16>(s.io + 0x122, 0xffff), st<u32>(s.io + 0x124, ~0u);
    } else {
        st<u32>(s.io + 0x120, ~0u), st<u16>(s.io + 0x12a, 0xff);
    }
    if (v & 0x4000) gba_irq(g, IRQ_SERIAL);
}

// ---------------------------------------------------------------- the Game Boy's
void gb_serial_write(Gb &g, u8 v, u64 now) {
    GbState &s = g.s;
    s.io[2] = v & 0x83;
    if (v & 0x80) g.port_use |= v & 1 ? PORT_SEND : PORT_LISTEN;
    const u64 time = (u64)(g.cgb && (v & 2) ? 32 : 1024) << s.shift;
    Cable *const c = g.cable && g.cable->n == 2 ? g.cable : nullptr;
    if ((v & 0x81) == 0x81) {
        s.serial_at = now + time, s.link_in = 0xff;
        if (c) {
            const u64 over = s.serial_at - c->zero[g.cable_id];
            c->act[g.cable_id].start = 2, c->act[g.cable_id].over = over;
            if (over <= c->at) g.stop = now;
        }
    } else if (!(v & 0x80) || !c) {
        s.serial_at = 0;
    }
    gb_resched(g);
}
void gb_serial_over(Gb &g) {
    GbState &s = g.s;
    s.serial_at = 0, s.io[1] = s.link_in, s.io[2] &= 0x7f;
    gb_irq(g, INT_SERIAL);
}

// ---------------------------------------------------------------- the cartridge's clock
s64 gba_clock(const Gba &g) {
    if (g.s.clock_base) return g.s.clock_base + (s64)((gba_now(g) - g.s.clock_from) >> 24);
    return g.wall_clock ? g.wall_clock() : 0;
}
s64 gb_clock(const Gb &g) {
    if (g.s.clock_base) return g.s.clock_base + (s64)((gb_now(g) - g.s.clock_from) >> 23);
    return g.wall_clock ? g.wall_clock() : 0;
}

// ---------------------------------------------------------------- no cartridge: the program comes by the port
enum { BOOT_MULTI = 1, BOOT_HEADER, BOOT_PALETTE, BOOT_DATA, BOOT_JOY_KEY = 16, BOOT_JOY_DATA, BOOT_JOY_SUM };
constexpr u32 k_program = 0x02000000, k_header = 0xc0;

void gba_wait_for_program(Gba &g) {
    GbaState &s = g.s;
    s.boot = BOOT_MULTI, s.boot_left = 0;
    s.c.halted = 1, s.c.budget = 0, s.ie = 0, s.ime = 0;
    st<u16>(s.io + 0x134, 0), st<u16>(s.io + 0x128, 0x2003);  // several consoles, 115200
    st<u16>(s.io + 0x12a, 0);
    st<u16>(s.io + 0x158, 0x18);  // (a GameCube: "ready for a program", and its key's first half to be read)
}
static void run_program(Gba &g, u32 entry, u8 how) {
    GbaState &s = g.s;
    s.ewram[0xc4] = how;
    if (how != 1) s.ewram[0xc5] = (u8)g.cable_id;  // (a GameCube's program has its port's number there already)
    s.boot = 0, s.c.halted = 0, s.c.leave = 1;
    s.c.r[15] = k_program + entry;
    // The port stays as it was for the transfer: a GameCube asks at once, and nobody answering is a program that failed; and by a cable some
    // send first a small program that takes the rest of it, with the port as it finds it
    st<u16>(s.io + 0x134, how == 1 ? 0xc000 : 0), st<u16>(s.io + 0x128, how == 1 ? 0 : 0x2003), st<u16>(s.io + 0x12a, 0), st<u16>(s.io + 0x158, 0);
    gba_mapped(g);
    log("[link] a program came by the cable: it starts\n");
}
// What the BIOS says to the one with the cartridge, a word at each of its words; ours goes with its next one
static void boot_multi(Gba &g, u16 word) {
    GbaState &s = g.s;
    const u32 bit = 1u << g.cable_id;
    u32 say = 0x7200 | bit;
    switch (s.boot) {
    case BOOT_HEADER:
        st<u16>(s.ewram + k_header - 2 * s.boot_left, word);
        s.boot_left--;
        say = s.boot_left << 8 | bit;
        if (!s.boot_left) s.boot = BOOT_PALETTE;
        break;
    case BOOT_PALETTE:
        if (word >> 8 == 0x63 || word >> 8 == 0x64) say = 0x7300 | (0x30 + g.cable_id);
        break;
    default:
        s.boot = BOOT_MULTI;
        if (word >> 8 == 0x61 && (word & bit)) s.boot = BOOT_HEADER, s.boot_left = k_header / 2, say = s.boot_left << 8 | bit;
        else if (word >> 8 != 0x62) say = 0;
    }
    st<u16>(s.io + 0x12a, (u16)say);
}
// SWI 0x25: the rest of the program, to all that said they were ready. (On the console it goes word by word, in some seconds.)
u32 multi_boot(Gba &g, u32 at, u32 mode) {
    if (!g.cable || g.cable->n < 2 || mode != 1) return 1;
    const u32 who = gba_rd8(g, at + 0x1e), from = gba_rd32(g, at + 0x20), to = gba_rd32(g, at + 0x24);
    const u32 size = to - from;
    if (from >= to || size > 0x40000 - k_header) return 1;
    bool any = false;
    for (int i = 1; i < g.cable->n; i++) {
        Gba &p = *g.cable->a[i];
        if (!(who >> i & 1) || p.s.boot != BOOT_PALETTE) continue;
        for (u32 k = 0; k < size; k++) p.s.ewram[k_header + k] = (u8)gba_rd8(g, from + k);
        run_program(p, 0xc0, 3), any = true;
    }
    return any ? 0 : 1;
}

// ---------------------------------------------------------------- a GameCube's controller port
u16 joy_read(Gba &g, u32 a) {
    if (a == 0x150 || a == 0x152) st<u16>(g.s.io + 0x158, ld<u16>(g.s.io + 0x158) & ~2);
    return ld<u16>(g.s.io + a);
}
void joy_write(Gba &g, u32 a, u16 v) {
    u8 *const io = g.s.io;
    if (a == 0x140) return st<u16>(io + a, (u16)((ld<u16>(io + a) & 7 & ~v) | (v & 0x40)));
    if (a == 0x158) return st<u16>(io + a, (u16)((ld<u16>(io + a) & ~0x30) | (v & 0x30)));
    if (a == 0x154 || a == 0x156) st<u16>(io + 0x158, ld<u16>(io + 0x158) | 8);
    st<u16>(io + a, v);
}

// The program a GameCube sends is scrambled with a key both agree on: ours first, then its own, which also tells the size
constexpr u32 k_our_key = 0x5d41c92b, k_ours_mix = 0x6f646573;
static u32 joy_size(u32 word) {  // (its key: three bytes of size and picture, one that adds them up, over one of two words)
    for (const u32 mix : {0x6177614bu, 0x6f646573u}) {
        const u32 x = word ^ mix;
        const u32 b0 = x & 255, b1 = x >> 8 & 255, b2 = x >> 16 & 255;
        if (((b0 + b1 + b2) | 0x80) % 256 != (x >> 24)) continue;
        if (((x & 0x200) != 0) != (mix == 0x6f646573u)) continue;
        return (((b0 & 0x7f) | (b1 & 0x7f) << 7 | (b2 & 1) << 14) << 3) + 0x200;
    }
    return 0;
}
// The status is part of the talk, and a GameCube's library gives up at any other: 0x08 to its reset and 0x18 from then on, until our key is
// read; to each of the program's words 0x20, and 0x10 more to the odd ones, so that it knows of a lost one; and at the end one more word to
// be read, by which it knows that the program was deciphered: the two last of its first 0x200 bytes, multiplied.
static int boot_joy(Gba &g, const u8 *out, int n, u8 *in) {
    GbaState &s = g.s;
    u8 &stat = s.io[0x158];
    if (out[0] == 0x14) {
        if (s.boot < BOOT_JOY_KEY) s.boot = BOOT_JOY_KEY, s.boot_left = 0;
        st<u32>(in, s.boot == BOOT_JOY_SUM ? s.boot_sum : k_our_key);
        in[4] = stat, stat &= ~8;
        if (s.boot == BOOT_JOY_SUM) run_program(g, 0xe0, 1);
        return 5;
    }
    if (n < 5 || s.boot < BOOT_JOY_KEY || s.boot == BOOT_JOY_SUM) return in[0] = stat, 1;
    u32 w = ld<u32>(out + 1);
    if (s.boot == BOOT_JOY_KEY) {
        s.boot_size = joy_size(w), s.boot_left = 0, s.boot_key = k_our_key ^ k_ours_mix, s.boot_crc = 0x15a0;
        if (s.boot_size > k_header && s.boot_size <= 0x40000) s.boot = BOOT_JOY_DATA;
        stat = 0x10;
        log("[joy] a program of %u bytes is coming\n", s.boot_size);
    } else {
        const u32 at = s.boot_left;
        stat = 0x20 | (at & 4) << 2;
        if (at >= s.boot_size) {  // (its sum: the cable's own checks are enough)
            s.boot_sum = ld<u32>(s.ewram + 0x1f8) * ld<u32>(s.ewram + 0x1fc), s.boot = BOOT_JOY_SUM;
            in[0] = stat, stat |= 8;
            return 1;
        }
        if (at >= k_header) {
            s.boot_key = s.boot_key * 0x6177614b + 1;
            w ^= s.boot_key ^ (0u - (at + k_program)) ^ 0x20796220;
        }
        st<u32>(s.ewram + at, w);
        s.boot_left += 4;
    }
    in[0] = stat;
    return 1;
}

int joy_command(Gba &g, const u8 *out, int n, u8 *in) {
    GbaState &s = g.s;
    if (n < 1) return 0;
    if (!s.boot && (rcnt(g) & 0xc000) != 0xc000) return 0;  // (its program doesn't listen now)
    u8 *const io = s.io;
    auto told = [&](u32 bit) {
        st<u16>(io + 0x140, ld<u16>(io + 0x140) | (u16)bit);
        if (ld<u16>(io + 0x140) & 0x40) gba_irq(g, IRQ_SERIAL);
    };
    switch (out[0]) {
    case 0xff:
        if (s.boot) {
            s.boot = BOOT_MULTI, io[0x158] = 0x18;
            return in[0] = 0, in[1] = 4, in[2] = 8, 3;
        }
        told(1);
        [[fallthrough]];
    case 0x00: in[0] = 0, in[1] = 4, in[2] = io[0x158]; return 3;
    case 0x14:
        if (s.boot) return boot_joy(g, out, n, in);
        memcpy(in, io + 0x154, 4);
        in[4] = io[0x158], io[0x158] &= ~8;
        return told(4), 5;
    case 0x15:
        if (s.boot) return boot_joy(g, out, n, in);
        if (n < 5) return 0;
        memcpy(io + 0x150, out + 1, 4);
        io[0x158] |= 2, in[0] = io[0x158];
        return told(2), 1;
    }
    return 0;
}

}  // namespace gbx
