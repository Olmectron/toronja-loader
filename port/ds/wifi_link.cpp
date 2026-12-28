// The DS's wireless frames between consoles (wifi_link.h)
#ifndef DS_SEAT  // (the first DS's only)
#include "wifi_link.h"

#include "../../third_party/3dsrecomp/runtime/localplay.h"
#ifdef __SWITCH__
#include <switch.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string.h>
#include <thread>

#if !defined(DS_LIBRARY) && !defined(DS_NET)  // (a DS game's program by itself: nobody near)
namespace localplay {
void set_mode(int) {}
bool available() { return false; }
bool start(Receiver) { return false; }
void stop() {}
void identity(uint64_t *seed, uint16_t name[10], uint8_t mac[6]) { *seed = 0, memset(name, 0, 20), memset(mac, 0, 6); }
bool host(uint32_t, int, const uint8_t *, size_t) { return false; }
void set_advert(const uint8_t *, size_t) {}
void unhost() {}
size_t scan(uint32_t, Found *, size_t) { return 0; }
bool join(const Found &, uint32_t *) { return false; }
void leave() {}
bool send(uint32_t, const uint8_t *, size_t) { return false; }
}
#endif

namespace ds::link::net {
namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
constexpr u32 KEY = 0x32575344;    // "DSW2": every DS game's rooms are one kind; the games know their own by the beacon
// a datagram: "DSW2", kind, number, rate, 0, time (8), ahead (4), its place in the sender's row (4), its size (2), took (8), the frame;
// then maybe the last frame sent before it, whole: a datagram lost on the way is back with the next one
constexpr size_t HEAD = 34;
constexpr int AGAIN = 5;           // milliseconds without an answer before the question is sent again; then twice as many, three times...
constexpr size_t ADVERT_HEAD = 12; // what a room says: "DSW2", its microsecond counter (8), its beacon

struct Seen {  // the datagrams that came from one console: the last one's place, and which of the 64 before it
    u32 top = 0;
    u64 mask = 0;
    bool fresh(u32 n) {
        const s32 d = (s32)(n - top);
        if (d > 0) return mask = d < 64 ? mask << d | 1 : 1, top = n, true;
        if (d <= -64 || (mask >> -d & 1)) return false;
        return mask |= 1ull << -d, true;
    }
};
struct Peer {  // HOST: a DS in the room
    u32 addr;
    Seen seen;
    u8 mac[6];
    int aid;
    Clock::time_point heard;
    int missed;  // answers that didn't come, one after another
    std::deque<Packet> early;  // READY: the answers that are here and not used yet (one, nearly always)
    bool kept;                 // the first of them is the answer to the command that has just gone out
    u8 used;                   // the number of the last one used
    u64 served;                // and the command it answered
};
struct Heard {
    localplay::Found found;
    std::vector<u8> beacon;
    u64 us;
    Clock::time_point at;  // when that counter was heard
};

std::mutex m;
std::condition_variable got, worked;
std::thread worker;
bool running, quit_asked, started;
Want wanted;
Clock::time_point wanted_at;
bool hosting, on_network;
std::vector<u8> advert;
bool advert_new;
std::vector<Heard> heard;
bool join_asked, leave_asked;
u8 room_mac[6], self_mac[6];
int self_aid;
u32 host_addr;
std::vector<Peer> peers;
std::deque<Packet> in, replies;
u64 made_after;                  // HOST: an answer made before this isn't for the command that is out
std::atomic<u64> waited{0}, waited_most{0};
Seen host_seen;
std::mutex sending;
u32 place;                       // (sending held) this console's own row
std::vector<u8> last_frame;      // (sending held) the last FRAME or REPLY sent
int last_left;                   // and how many of the next datagrams take it along
u64 last_reply_at = ~0ull;       // (sending held) the command it answered
std::atomic<u32> sent_again{0}, came_early{0};

void put32(u8 *p, u32 v) { memcpy(p, &v, 4); }
void waited_since(Clock::time_point t0) {
    const u64 ns = (u64)std::chrono::nanoseconds(Clock::now() - t0).count();
    waited += ns;
    if (ns > waited_most) waited_most = ns;
}

// (sending held)
std::vector<u8> pack(const Packet &p) {
    std::vector<u8> b(HEAD + p.frame.size());
    put32(&b[0], KEY);
    b[4] = p.kind, b[5] = p.aid, b[6] = p.rate, b[7] = 0;
    memcpy(&b[8], &p.at, 8);
    put32(&b[16], p.ahead);
    put32(&b[20], ++place);
    b[24] = (u8)p.frame.size(), b[25] = (u8)(p.frame.size() >> 8);
    memcpy(&b[26], &p.took, 8);
    if (!p.frame.empty()) memcpy(&b[HEAD], p.frame.data(), p.frame.size());
    return b;
}

void post(const Packet &p, const u32 *to, int n) {
    std::lock_guard<std::mutex> lk(sending);
    std::vector<u8> b = pack(p);
    if (b.size() > localplay::PACKET_MAX) return;
    const size_t alone = b.size();
    if (last_left > 0 && alone + last_frame.size() <= localplay::PACKET_MAX) last_left--, b.insert(b.end(), last_frame.begin(), last_frame.end());
    for (int i = 0; i < n; i++) localplay::send(to[i], b.data(), b.size());
    if (p.kind == FRAME || p.kind == REPLY) {
        b.resize(alone);
        last_frame.swap(b), last_left = 2;
        last_reply_at = p.kind == REPLY ? p.at : ~0ull;
    }
}
// the last frame once more, to one
void post_again(u32 to) {
    std::lock_guard<std::mutex> lk(sending);
    if (last_frame.empty()) return;
    sent_again++;
    localplay::send(to, last_frame.data(), last_frame.size());
}

void on_datagram(u32 from, const u8 *data, size_t size, bool again);
void on_packet(u32 from, const u8 *data, size_t size) {
#ifdef __SWITCH__
    // (this thread shares the game's core: before it, or an answer waits for the game to have nothing to do)
    static thread_local bool first = true;
    if (first) first = false, svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2b);
#endif
    u32 key;
    if (size < HEAD) return;
    memcpy(&key, data, 4);
    if (key != KEY) return;
    const size_t own = HEAD + (data[24] | data[25] << 8);
    if (own > size) return;
    if (size >= own + HEAD && size == own + HEAD + (data[own + 24] | data[own + 25] << 8)) on_datagram(from, data + own, size - own, true);
    on_datagram(from, data, own, false);
}
void on_datagram(u32 from, const u8 *data, size_t size, bool again) {
    u32 row;
    memcpy(&row, data + 20, 4);
    Packet p;
    p.kind = data[4], p.aid = data[5] & 15, p.rate = data[6];
    memcpy(&p.at, data + 8, 8);
    memcpy(&p.ahead, data + 16, 4);
    memcpy(&p.took, data + 26, 8);
    p.frame.assign(data + HEAD, data + size);
    std::lock_guard<std::mutex> lk(m);
    if (hosting) {
        auto it = std::find_if(peers.begin(), peers.end(), [&](const Peer &q) { return q.addr == from; });
        if (p.kind == BYE) {
            if (it != peers.end()) log("[wifi] a DS left the room\n"), peers.erase(it);
            return;
        }
        if (it == peers.end()) {
            if (p.kind != STATUS || p.frame.size() < 6 || peers.size() >= 15) return;
            peers.push_back({from, {}, {}, 0, Clock::now(), 0, {}, false, 0, ~0ull});
            it = peers.end() - 1;
            log("[wifi] a DS came to the room (%zu in it besides this one)\n", peers.size());
        }
        it->heard = Clock::now();
        if (!it->seen.fresh(row)) return;
        if (p.kind == STATUS && p.frame.size() >= 6) {
            memcpy(it->mac, p.frame.data(), 6);
            if (it->aid != p.aid) it->aid = p.aid, it->missed = 0;
            return;
        }
        if (p.kind == READY) {
            const u8 n = p.took & 15;
            if (!n || n == it->used) return;  // (it has come after the answer it was: used already)
            it->missed = 0, it->aid = p.aid;
            it->early.push_back(std::move(p));
            if (it->early.size() > 4) it->early.pop_front(), it->kept = false;
            got.notify_all();
            return;
        }
        if (p.kind == REPLY) {
            it->missed = 0, it->aid = p.aid;
            if (p.at == it->served) return;  // (answered by the one that was here before)
            if (const u8 n = p.took & 15) {
                it->used = n;
                for (auto e = it->early.begin(); e != it->early.end(); ++e)
                    if ((e->took & 15) == n) {
                        it->early.erase(e), it->kept = false;
                        break;
                    }
            }
            replies.push_back(std::move(p));
            if (replies.size() > 64) replies.pop_front();
            got.notify_all();
            return;
        }
    } else if (!on_network || from != host_addr) {
        return;
    } else if (!host_seen.fresh(row)) {
        // (the room's DS asks again: the answer to this one is what was lost)
        bool answered;
        {
            std::lock_guard<std::mutex> s(sending);
            answered = !again && p.kind == FRAME && p.at == last_reply_at;
        }
        if (answered) post_again(from);
        return;
    }
    if (p.kind != FRAME && p.kind != TIME) return;
    in.push_back(std::move(p));
    if (in.size() > 512) in.pop_front();
    got.notify_all();
}

// (m held) what goes to whom: the room's DS to all the others, these to it
void addresses(u32 *to, int *n) {
    *n = 0;
    if (hosting)
        for (const Peer &p : peers) to[(*n)++] = p.addr;
    else if (on_network)
        to[(*n)++] = host_addr;
}

void run() {
#ifdef __SWITCH__
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2b);  // (little to do, and some of it can't wait for the game's core to be idle)
#endif
    std::unique_lock<std::mutex> lk(m);
    Clock::time_point host_after{}, advert_after{}, status_after{};
    bool failed_told = false;
    while (!quit_asked) {
        const auto now = Clock::now();
        // nothing asked of it for a while (the game turned its wireless off): the console's own Wi-Fi back to what it was doing
        const Want w = now - wanted_at > milliseconds(3000) ? NOTHING : wanted;
        if (!started && w != NOTHING) {
            lk.unlock();
            const bool ok = localplay::start(on_packet);
            lk.lock();
            started = ok;
            if (!ok) {
                if (!failed_told) log("[wifi] no link to other consoles\n"), failed_told = true;
                worked.wait_for(lk, milliseconds(3000));
                continue;
            }
        }
        if (hosting && w != HOST) {
            hosting = false, peers.clear(), replies.clear(), in.clear();
            lk.unlock(), localplay::unhost(), lk.lock();
            log("[wifi] the room was closed\n");
        }
        if (on_network && (w != LOOK || leave_asked)) {
            Packet bye;
            bye.kind = BYE;
            const u32 to = host_addr;
            on_network = false, in.clear();
            lk.unlock(), post(bye, &to, 1), localplay::leave(), lk.lock();
            log("[wifi] left the room\n");
        }
        leave_asked = false;
        if (started && w == NOTHING) {
            started = false, heard.clear();
            lk.unlock(), localplay::stop(), lk.lock();
            log("[wifi] the link is off\n");
        }
        if (w == HOST && !hosting && !advert.empty() && now >= host_after) {
            const std::vector<u8> a = advert;
            advert_new = false;
            lk.unlock();
            const bool ok = localplay::host(KEY, 16, a.data(), a.size());
            lk.lock();
            hosting = ok, peers.clear();
            host_after = Clock::now() + milliseconds(3000);
            log(ok ? "[wifi] a room is open: others can find this DS\n" : "[wifi] the room couldn't be opened\n");
        }
        if (hosting) {
            if (advert_new && now >= advert_after) {
                const std::vector<u8> a = advert;
                advert_new = false, advert_after = now + milliseconds(100);
                lk.unlock(), localplay::set_advert(a.data(), a.size()), lk.lock();
            }
            const size_t before = peers.size();
            peers.erase(std::remove_if(peers.begin(), peers.end(), [&](const Peer &p) { return now - p.heard > milliseconds(4000); }), peers.end());
            if (peers.size() != before) log("[wifi] a DS is gone: nothing heard from it\n");
        }
        if (w == LOOK && !on_network && started) {
            if (join_asked) {
                const auto it = std::find_if(heard.begin(), heard.end(), [](const Heard &h) { return !memcmp(&h.beacon[10], room_mac, 6); });
                bool ok = false;
                u32 addr = 0;
                if (it != heard.end()) {
                    const localplay::Found f = it->found;
                    lk.unlock(), ok = localplay::join(f, &addr), lk.lock();
                    host_seen = {};
                }
                on_network = ok, host_addr = addr, join_asked = false, status_after = {}, in.clear();
                log(ok ? "[wifi] in the room\n" : "[wifi] couldn't get into the room\n");
                got.notify_all();
            } else {
                static localplay::Found found[16];
                lk.unlock();
                const size_t n = localplay::scan(KEY, found, 16);
                lk.lock();
                const auto t = Clock::now();
                std::vector<Heard> now_heard;
                for (size_t i = 0; i < n; i++) {
                    const localplay::Found &f = found[i];
                    u32 key;
                    memcpy(&key, f.advert, 4);
                    if (f.advert_size < ADVERT_HEAD + 36 || key != KEY) continue;
                    Heard h{f, std::vector<u8>(f.advert + ADVERT_HEAD, f.advert + f.advert_size), 0, t};
                    memcpy(&h.us, f.advert + 4, 8);
                    // (its counter goes on by itself between two times it is heard)
                    for (const Heard &old : heard)
                        if (!memcmp(&old.beacon[10], &h.beacon[10], 6) && !memcmp(old.found.advert + 4, f.advert + 4, 8)) h.at = old.at;
                    now_heard.push_back(std::move(h));
                }
                if (now_heard.size() != heard.size()) log("[wifi] %zu rooms heard\n", now_heard.size());
                heard.swap(now_heard);
            }
        }
        if (on_network && now >= status_after) {
            Packet p;
            p.kind = STATUS, p.aid = (u8)self_aid, p.frame.assign(self_mac, self_mac + 6);
            const u32 to = host_addr;
            status_after = now + milliseconds(300);
            lk.unlock(), post(p, &to, 1), lk.lock();
        }
        worked.wait_for(lk, milliseconds(15));
    }
    const bool h = hosting, o = on_network, s = started;
    const u32 to = host_addr;
    hosting = on_network = started = false;
    lk.unlock();
    if (h) localplay::unhost();
    if (o) {
        Packet bye;
        bye.kind = BYE;
        post(bye, &to, 1), localplay::leave();
    }
    if (s) localplay::stop();
}
}  // namespace

bool available() { return localplay::available(); }

void want(Want w) {
    if (!available()) return;
    std::lock_guard<std::mutex> lk(m);
    if (w == NOTHING) {
        wanted = w;
        return;
    }
    if (!running) running = true, quit_asked = false, worker = std::thread(run);
    if (w != wanted) worked.notify_all();
    wanted = w, wanted_at = Clock::now();
}

void beacon(const std::vector<u8> &frame, u64 us) {
    std::vector<u8> a(ADVERT_HEAD);
    put32(&a[0], KEY);
    memcpy(&a[4], &us, 8);
    a.insert(a.end(), frame.begin(), frame.end());
    if (a.size() > localplay::ADVERT_MAX) a.resize(localplay::ADVERT_MAX);
    std::lock_guard<std::mutex> lk(m);
    // (only a new counter: once a second is enough)
    static Clock::time_point last;
    const bool same = advert.size() == a.size() && a.size() > ADVERT_HEAD + 36 && !memcmp(&advert[ADVERT_HEAD], &a[ADVERT_HEAD], 22) &&
                      !memcmp(&advert[ADVERT_HEAD + 32], &a[ADVERT_HEAD + 32], a.size() - ADVERT_HEAD - 32);
    if (same && Clock::now() - last < milliseconds(1000)) return;
    last = Clock::now();
    advert.swap(a), advert_new = true;
}

void rooms(std::vector<Room> &out) {
    out.clear();
    std::lock_guard<std::mutex> lk(m);
    const auto now = Clock::now();
    for (const Heard &h : heard) {
        Room r;
        memcpy(r.mac, &h.beacon[10], 6);
        r.beacon = h.beacon;
        r.us = h.us + (u64)std::chrono::duration_cast<std::chrono::microseconds>(now - h.at).count();
        out.push_back(std::move(r));
    }
}

bool join(const u8 mac[6]) {
    std::unique_lock<std::mutex> lk(m);
    memcpy(room_mac, mac, 6);
    join_asked = true;
    worked.notify_all();
    got.wait_for(lk, milliseconds(12000), [] { return !join_asked; });
    join_asked = false;
    return on_network;
}
void leave() {
    std::lock_guard<std::mutex> lk(m);
    leave_asked = on_network;
    worked.notify_all();
}
bool joined(u8 mac[6]) {
    std::lock_guard<std::mutex> lk(m);
    if (on_network && mac) memcpy(mac, room_mac, 6);
    return on_network;
}
void set_self(const u8 mac[6], int aid) {
    std::lock_guard<std::mutex> lk(m);
    if (!memcmp(self_mac, mac, 6) && self_aid == aid) return;
    memcpy(self_mac, mac, 6), self_aid = aid;
    if (!on_network) return;
    Packet p;
    p.kind = STATUS, p.aid = (u8)aid, p.frame.assign(mac, mac + 6);
    post(p, &host_addr, 1);
}

void send(const Packet &p) {
    u32 to[16];
    int n;
    {
        std::lock_guard<std::mutex> lk(m);
        addresses(to, &n);
    }
    if (n) post(p, to, n);
}

bool next(Packet &p) {
    std::lock_guard<std::mutex> lk(m);
    if (in.empty()) return false;
    p = std::move(in.front());
    in.pop_front();
    return true;
}
bool wait(int ms) {
    const auto t0 = Clock::now();
    std::unique_lock<std::mutex> lk(m);
    const bool ok = got.wait_for(lk, milliseconds(ms), [] { return !in.empty() || !on_network; }) && !in.empty();
    waited_since(t0);
    return ok;
}

bool known(const u8 mac[6]) {
    std::lock_guard<std::mutex> lk(m);
    for (const Peer &p : peers)
        if (!memcmp(p.mac, mac, 6)) return true;
    return false;
}
unsigned aids() {
    std::lock_guard<std::mutex> lk(m);
    unsigned b = 0;
    for (const Peer &p : peers)
        if (p.aid) b |= 1u << p.aid;
    return b;
}
int consoles() {
    std::lock_guard<std::mutex> lk(m);
    return (int)peers.size();
}

// (m held) the answers that aren't for this command, or that the game has put another in the place of, out
void only_last(Peer &p) {
    while (!p.early.empty() && (p.early.size() > 1 || p.early.front().at <= made_after)) p.early.pop_front();
}
u64 ready(unsigned wanted, u64 after) {
    std::lock_guard<std::mutex> lk(m);
    u64 took = 0;
    made_after = after;
    for (Peer &p : peers) {
        p.kept = false;
        if (!p.aid || !(wanted >> p.aid & 1)) continue;
        only_last(p);
        if (p.early.empty()) continue;
        p.kept = true;
        took |= (p.early.front().took & 15) << p.aid * 4;
    }
    return took;
}

bool reply(u64 at, int aid, Packet &out) {
    const auto t0 = Clock::now();
    std::unique_lock<std::mutex> lk(m);
    auto who = [&] { return std::find_if(peers.begin(), peers.end(), [&](const Peer &p) { return p.aid == aid; }); };
    if (who() == peers.end()) return false;
    auto here = [&] {
        const auto p = who();
        if (p != peers.end() && !p->kept) only_last(*p);
        if (p != peers.end() && !p->early.empty()) {
            out = std::move(p->early.front());
            p->early.pop_front();
            p->kept = false, p->used = out.took & 15, p->served = at, p->missed = 0;
            came_early++;
            return true;
        }
        for (auto it = replies.begin(); it != replies.end(); ++it)
            if (it->at == at && it->aid == aid) {
                out = std::move(*it);
                replies.erase(it);
                return true;
            }
        return false;
    };
    // (one that answers is worth waiting for: without its answer the game thinks it was lost. One that has stopped isn't)
    const int ms = who()->missed < 4 ? 60 : 2;
    bool ok = here();
    for (int left = ms, step = AGAIN; !ok && left > 0; left -= step, step += AGAIN) {
        ok = got.wait_for(lk, milliseconds(std::min(left, step)), here);
        const auto p = who();
        if (p == peers.end()) break;
        if (!ok && left > step) post_again(p->addr);
    }
    waited_since(t0);
    if (!ok)
        if (const auto p = who(); p != peers.end() && ++p->missed == 4) log("[wifi] DS %d has stopped answering\n", aid);
    return ok;
}

u64 waited_ns() { return waited.exchange(0); }
u64 waited_most_ns() { return waited_most.exchange(0); }
u32 asked_again() { return sent_again.exchange(0); }
u32 were_ready() { return came_early.exchange(0); }

void stop() {
    {
        std::lock_guard<std::mutex> lk(m);
        if (!running) return;
        quit_asked = true;
        worked.notify_all();
    }
    worker.join();
    std::lock_guard<std::mutex> lk(m);
    running = false, wanted = NOTHING;
    advert.clear(), heard.clear(), peers.clear(), in.clear(), replies.clear();
}

}  // namespace ds::link::net
#endif
