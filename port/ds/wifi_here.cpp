// The wireless of the DSs at this console (wifi_here.h)
#ifndef DS_SEAT  // (once in the program, whichever of its DSs asks)
#include "wifi_here.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <thread>

namespace dshere {
std::atomic<bool> several{false};
namespace {
using Clock = std::chrono::steady_clock;
using u64 = uint64_t;
constexpr u64 k_hz = 33513982;
constexpr u64 k_gone = k_hz;          // a room nobody has kept open for this long is closed, and one that doesn't take part is out of it
constexpr u64 k_late = 1500;          // a DS this far past a command's end without an answer to it has none
constexpr u64 k_next = k_hz / 100;    // for this long after a command its answer may come in the next picture
constexpr int k_spin_us = 25;         // looked at again and again this long, before the thread is given up

struct Seat {
    std::atomic<bool> runs{false};
    std::atomic<u64> now{0};          // its time
    std::atomic<u64> until{~0ull};     // asleep until the other's is this
    Want want = NOTHING;
    u64 wanted_at = 0;
    bool hosts = false;
    std::vector<uint8_t> beacon;
    u64 beacon_us = 0, beacon_at = 0;
    std::atomic<int> room{-1};         // whose room it is in
    uint8_t mac[6] = {};
    int aid = 0;
    uint8_t room_mac[6] = {};
    std::deque<Packet> in;
    std::atomic<int> n_in{0};          // (how many: asked for much more often than there are any)
    // its answers to the room's DS: those made before they were asked for, and those after
    std::deque<Packet> early, replies;
    uint8_t used = 0;                  // the number of the last one used
    u64 served = ~0ull, made_after = 0;  // the command it answered; and an answer made before this isn't for the one that is out
    std::atomic<u64> waited{0}, waited_most{0};
    std::atomic<uint32_t> came_early{0};
} seats[k_seats];

std::mutex m;
std::condition_variable moved;
int asleep = 0;  // (m held)

// something changed that another may be waiting for
void stir() {
    std::lock_guard<std::mutex> lk(m);
    if (asleep) moved.notify_all();
}

// until done(), which is called with m held, or the other's time is that. False: far too long, which no DS that runs takes
template <class F> bool wait_for(Seat &s, u64 until, F done_held) {
    auto done = [&] {
        std::lock_guard<std::mutex> lk(m);
        return done_held();
    };
    if (done()) return true;
    const auto t0 = Clock::now();
    bool ok = false;
    for (int i = 0; !ok; i++) {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ volatile("yield");
#endif
        ok = done();
        if (!ok && (i & 15) == 15 && Clock::now() - t0 > std::chrono::microseconds(k_spin_us)) break;
    }
    if (!ok) {
        std::unique_lock<std::mutex> lk(m);
        asleep++;
        s.until = until;  // (before the look: a time told after it sees this, and stirs)
        while (!(ok = done_held()) && Clock::now() - t0 < std::chrono::seconds(3)) moved.wait_for(lk, std::chrono::milliseconds(4));
        s.until = ~0ull;
        asleep--;
    }
    const u64 ns = (u64)std::chrono::nanoseconds(Clock::now() - t0).count();
    s.waited += ns;
    if (ns > s.waited_most) s.waited_most = ns;
    return ok;
}

// (m held)
bool in_room_of(const Seat &g, int host) { return g.room == host && seats[host].hosts; }
void out(Seat &s) { s.room = -1, s.in.clear(), s.n_in = 0, s.early.clear(), s.replies.clear(), s.used = 0, s.served = ~0ull; }
void shut(int host) {
    Seat &h = seats[host];
    if (!h.hosts) return;
    h.hosts = false, h.beacon.clear(), h.in.clear(), h.n_in = 0;
    for (Seat &g : seats)
        if (g.room == host) out(g);
    fprintf(stderr, "[wifi] DS %d's room was closed\n", host + 1);
}
Seat *guest(int host, int aid) {
    for (Seat &g : seats)
        if (in_room_of(g, host) && g.aid == aid) return &g;
    return nullptr;
}
// the answers that aren't for this command, or that the game has put another in the place of, out
void only_last(Seat &g) {
    while (!g.early.empty() && (g.early.size() > 1 || g.early.front().at <= g.made_after)) g.early.pop_front();
}
}  // namespace

void open() {
    std::lock_guard<std::mutex> lk(m);
    for (Seat &s : seats) {
        out(s);
        s.runs = false, s.now = 0, s.want = NOTHING, s.hosts = false, s.beacon.clear(), s.aid = 0;
    }
    several = true;
}
void close() {
    std::lock_guard<std::mutex> lk(m);
    several = false;
    for (Seat &s : seats) out(s), s.hosts = false, s.want = NOTHING;
    moved.notify_all();
}
void picture_begins() {
    for (Seat &s : seats) s.runs = true;
}
void picture_ends(int seat) {
    seats[seat].runs = false;
    stir();
}
void told(int seat, u64 now) {
    Seat &s = seats[seat];
    if ((s.hosts || s.room >= 0) && now - s.wanted_at > k_gone && now > s.wanted_at) {  // (its wireless was turned off)
        std::lock_guard<std::mutex> lk(m);
        shut(seat);
        out(s);
        s.want = NOTHING;
    }
    s.now = now;
    for (const Seat &o : seats)
        if (now >= o.until) return stir();
}

u64 room_time(int seat) {
    const int h = seats[seat].room;
    if (h < 0 || !seats[h].runs) return ~0ull;
    return seats[h].now;
}
void wait_room(int seat, u64 until) {
    if (!wait_for(seats[seat], until, [&] { return seats[seat].n_in || room_time(seat) >= until; })) {
        std::lock_guard<std::mutex> lk(m);
        fprintf(stderr, "[wifi] DS %d waits for the other for too long: out of its room\n", seat + 1);
        out(seats[seat]);
    }
}

void want(int seat, Want w) {
    std::lock_guard<std::mutex> lk(m);
    Seat &s = seats[seat];
    if (w != HOST) shut(seat);
    s.want = w, s.wanted_at = s.now;
}
void beacon(int seat, const std::vector<uint8_t> &frame, u64 us) {
    std::lock_guard<std::mutex> lk(m);
    Seat &s = seats[seat];
    if (frame.size() < 36 || s.want != HOST) return;
    if (!s.hosts) fprintf(stderr, "[wifi] a room is open: DS %d's\n", seat + 1);
    s.hosts = true, s.beacon = frame, s.beacon_us = us, s.beacon_at = s.now;
}
void rooms(int seat, std::vector<Room> &to) {
    to.clear();
    std::lock_guard<std::mutex> lk(m);
    const u64 now = seats[seat].now;
    for (int i = 0; i < k_seats; i++) {
        const Seat &s = seats[i];
        if (i == seat || !s.hosts) continue;
        Room r;
        memcpy(r.mac, &s.beacon[10], 6);
        r.beacon = s.beacon;
        r.us = s.beacon_us + (now > s.beacon_at ? (now - s.beacon_at) * 1000000 / k_hz : 0);
        to.push_back(std::move(r));
    }
}
bool join(int seat, const uint8_t mac[6]) {
    std::lock_guard<std::mutex> lk(m);
    Seat &s = seats[seat];
    for (int i = 0; i < k_seats; i++) {
        if (i == seat || !seats[i].hosts || memcmp(&seats[i].beacon[10], mac, 6)) continue;
        out(s);
        memcpy(s.room_mac, mac, 6);
        s.aid = 0, s.wanted_at = s.now, s.room = i;
        fprintf(stderr, "[wifi] DS %d is in DS %d's room\n", seat + 1, i + 1);
        return true;
    }
    return false;
}
void leave(int seat) {
    std::lock_guard<std::mutex> lk(m);
    if (seats[seat].room >= 0) fprintf(stderr, "[wifi] DS %d left the room\n", seat + 1);
    out(seats[seat]);
    moved.notify_all();
}
bool joined(int seat, uint8_t mac[6]) {
    if (seats[seat].room < 0) return false;
    if (mac) memcpy(mac, seats[seat].room_mac, 6);
    return true;
}
void set_self(int seat, const uint8_t mac[6], int aid) {
    std::lock_guard<std::mutex> lk(m);
    memcpy(seats[seat].mac, mac, 6), seats[seat].aid = aid;
}

void send(int seat, const Packet &p) {
    {
        std::lock_guard<std::mutex> lk(m);
        Seat &s = seats[seat];
        auto give = [&](Seat &to) {
            to.in.push_back(p);
            if (to.in.size() > 512) to.in.pop_front();
            to.n_in = (int)to.in.size();
        };
        if (s.hosts) {
            for (Seat &g : seats)
                if (in_room_of(g, seat)) give(g);
        } else if (const int h = s.room; h >= 0) {
            if (p.kind == READY) {
                const uint8_t n = p.took & 15;
                if (!n || n == s.used) return;  // (it has come after the answer it was: used already)
                s.early.push_back(p);
                if (s.early.size() > 4) s.early.pop_front();
            } else if (p.kind == REPLY) {
                if (p.at == s.served) return;  // (answered by the one that was here before)
                if (const uint8_t n = p.took & 15) {
                    s.used = n;
                    for (auto e = s.early.begin(); e != s.early.end(); ++e)
                        if ((e->took & 15) == n) {
                            s.early.erase(e);
                            break;
                        }
                }
                s.replies.push_back(p);
                if (s.replies.size() > 8) s.replies.pop_front();
            } else {
                give(seats[h]);
            }
        }
    }
    stir();
}
bool next(int seat, Packet &p) {
    if (!seats[seat].n_in) return false;
    std::lock_guard<std::mutex> lk(m);
    std::deque<Packet> &q = seats[seat].in;
    if (q.empty()) return false;
    p = std::move(q.front());
    q.pop_front();
    seats[seat].n_in = (int)q.size();
    return true;
}

bool known(int seat, const uint8_t mac[6]) {
    std::lock_guard<std::mutex> lk(m);
    for (const Seat &g : seats)
        if (in_room_of(g, seat) && !memcmp(g.mac, mac, 6)) return true;
    return false;
}
unsigned aids(int seat) {
    std::lock_guard<std::mutex> lk(m);
    unsigned b = 0;
    for (const Seat &g : seats)
        if (in_room_of(g, seat) && g.aid) b |= 1u << g.aid;
    return b;
}
int consoles(int seat) {
    std::lock_guard<std::mutex> lk(m);
    int n = 0;
    for (const Seat &g : seats) n += in_room_of(g, seat);
    return n;
}

u64 ready(int seat, unsigned wanted, u64 after) {
    std::lock_guard<std::mutex> lk(m);
    u64 took = 0;
    for (Seat &g : seats) {
        if (!in_room_of(g, seat) || !g.aid || !(wanted >> g.aid & 1)) continue;
        g.made_after = after;
        only_last(g);
        if (!g.early.empty()) took |= (u64)(g.early.front().took & 15) << g.aid * 4;
    }
    return took;
}
int reply(int seat, u64 at, int aid, Packet &to, u64 now) {
    int got = 0;
    const bool there = wait_for(seats[seat], now + k_late + 1, [&] {
        Seat *g = guest(seat, aid);
        if (!g) return true;
        // (its time, or that its picture is over, comes after what it sent until then: so that first, and then what is here)
        const bool ended = !g->runs, over = g->now > now + k_late;
        only_last(*g);
        if (!g->early.empty()) {
            to = std::move(g->early.front());
            g->early.pop_front();
            g->used = to.took & 15, g->served = at;
            g->came_early++;
            return got = 1, true;
        }
        while (!g->replies.empty() && g->replies.front().at < at) g->replies.pop_front();
        if (!g->replies.empty() && g->replies.front().at == at) {
            to = std::move(g->replies.front());
            g->replies.pop_front();
            return got = 1, true;
        }
        if (ended && !over && now < at + k_next) got = 2;
        return ended || over;
    });
    return there ? got : 0;
}

uint32_t were_ready(int seat) {
    uint32_t n = 0;
    for (Seat &g : seats)
        if (&g != &seats[seat]) n += g.came_early.exchange(0);
    return n;
}
u64 waited_ns(int seat) { return seats[seat].waited.exchange(0); }
u64 waited_most_ns(int seat) { return seats[seat].waited_most.exchange(0); }

}  // namespace dshere
#endif
