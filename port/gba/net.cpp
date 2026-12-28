#include "net.h"

#include "../../third_party/3dsrecomp/runtime/localplay.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace localplay {
void set_mode(int mode);  // 1 the local wireless, 2 the network
}

namespace gbx {
namespace {
constexpr u32 k_key = 0x4c424754;   // (tells our rooms from other programs')
constexpr u32 k_mark = 0x31474254;  // each datagram's first word
constexpr size_t k_piece = 1200, k_small = 1000;
struct Head {
    u32 mark, id, at, got;
    u16 size, flags;  // 1: goodbye; 2: not the stream, but what is lacking of the other's (from, to)...
    u32 time, echo;   // milliseconds; the last one heard, sent back
};

// (the receiver is called on a thread of the link's own)
std::mutex g_mutex;
std::condition_variable g_came;
std::deque<std::pair<u32, std::vector<u8>>> g_in;
void received(uint32_t from, const uint8_t *data, size_t n) {
    std::lock_guard<std::mutex> lk(g_mutex);
    if (g_in.size() < 2048) g_in.push_back({from, std::vector<u8>(data, data + n)});
    g_came.notify_one();
}
std::vector<u8> advert_of(const Net::Room &r) {
    Put p;
    p << (u8)1 << (u8)r.kind << (u8)r.players << (u8)r.most << r.extra;
    p.str(r.name.substr(0, 60)).str(r.what.substr(0, 100));
    p << (u8)(r.by_itself | r.busy << 1) << r.id << r.family;  // (older programs look no further than the names)
    return p.v;
}
}  // namespace

double net_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

std::vector<u8> pack(const std::vector<u8> &v) {  // [how many as they are][how many zeros][those bytes]...
    std::vector<u8> o;
    o.reserve(v.size() / 2 + 64);
    for (size_t i = 0; i < v.size();) {
        size_t e = i;
        while (e < v.size() && e - i < 0xffff) {
            if (!v[e] && e + 6 <= v.size() && !(v[e + 1] | v[e + 2] | v[e + 3] | v[e + 4] | v[e + 5])) break;
            e++;
        }
        size_t z = e;
        while (z < v.size() && !v[z] && z - e < 0xffff) z++;
        const u16 n[2] = {(u16)(e - i), (u16)(z - e)};
        o.insert(o.end(), (const u8 *)n, (const u8 *)n + 4), o.insert(o.end(), v.begin() + (long)i, v.begin() + (long)e);
        i = z;
    }
    return o;
}
bool unpack(const u8 *p, size_t n, std::vector<u8> &out) {
    out.clear();
    for (size_t i = 0; i < n;) {
        if (n - i < 4) return false;
        const size_t a = ld<u16>(p + i), z = ld<u16>(p + i + 2);
        i += 4;
        if (n - i < a || out.size() + a + z > (8u << 20)) return false;
        out.insert(out.end(), p + i, p + i + a), out.resize(out.size() + z);
        i += a;
    }
    return true;
}

bool Net::open(int by) {
    close();
    how = by;
    if (how == OFF) return false;
    {
        std::lock_guard<std::mutex> lk(g_mutex);
        g_in.clear();
    }
    localplay::set_mode(how);
    const double t = net_seconds();
    on = localplay::start(received);
    log("[net] %s %s (%.1f s)\n", how == WIRELESS ? "the local wireless" : "the local network", on ? "is on" : "couldn't be used", net_seconds() - t);
    return on;
}
void Net::close() {
    if (!on) return;
    for (auto &[n, p] : peers)
        if (!p.gone) p.gone = true, datagram(p, p.acked, 0), datagram(p, p.acked, 0);
    alone();
    localplay::stop();
    peers.clear(), msgs.clear(), on = false;
    log("[net] off\n");
}
void Net::alone() {
    drop_all();
    // (the local wireless ends with the room: what was just said has to be out of here by then)
    if (how == WIRELESS && !peers.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(60));
    if (hosting) localplay::unhost();
    else if (joined) localplay::leave();
    hosting = joined = false;
}
bool Net::host(const Room &r) {
    if (!on) return false;
    mine = r;
    const std::vector<u8> a = advert_of(r);
    return hosting = localplay::host(k_key, (int)r.most, a.data(), a.size());
}
void Net::update(const Room &r) {
    mine = r;
    const std::vector<u8> a = advert_of(r);
    if (hosting) localplay::set_advert(a.data(), a.size());
}
void Net::unhost() {
    if (hosting) localplay::unhost();
    hosting = false;
}
std::vector<Net::Room> Net::rooms() {
    std::vector<Room> v;
    if (!on) return v;
    static localplay::Found f[8];
    const size_t n = localplay::scan(k_key, f, 8);
    for (size_t i = 0; i < n; i++) {
        std::vector<u8> a(f[i].advert, f[i].advert + f[i].advert_size);
        Take t(a);
        Room r;
        const u8 version = t.get<u8>();
        r.kind = t.get<u8>(), r.players = t.get<u8>(), r.most = t.get<u8>(), r.extra = t.get<u32>();
        r.name = t.str(), r.what = t.str(), r.addr = f[i].addr, r.token = f[i].token, r.advert = a;
        if (!t.ok || version != 1) continue;
        const u8 how = t.get<u8>();
        r.by_itself = how & 1, r.busy = how >> 1 & 1, r.id = t.get<u32>(), r.family = t.get<u32>();  // (zeros from an older program)
        v.push_back(r);
    }
    return v;
}
int Net::join(const Room &r) {
    if (!on) return -1;
    localplay::Found f = {};
    f.addr = r.addr, f.token = r.token, f.advert_size = (uint16_t)r.advert.size();
    memcpy(f.advert, r.advert.data(), std::min(r.advert.size(), localplay::ADVERT_MAX));
    u32 at = 0;
    if (!localplay::join(f, &at)) return -1;
    joined = true;
    Peer p;
    p.addr = at, p.heard = p.moved = net_seconds();
    p.id = (u32)std::chrono::steady_clock::now().time_since_epoch().count() | 1;
    peers[count] = p;
    return count++;
}

void Net::datagram(Peer &p, u32 at, size_t n) {
    u8 b[sizeof(Head) + k_piece];
    const u32 now = (u32)(u64)(net_seconds() * 1000);
    const Head h = {k_mark, p.id, at, p.got, (u16)n, (u16)(p.gone ? 1 : 0), now, p.echo};
    memcpy(b, &h, sizeof h);
    if (n) memcpy(b + sizeof h, p.out.data() + (at - p.acked), n);
    localplay::send(p.addr, b, sizeof h + n);
    p.said = net_seconds(), p.owe = false, p.echo = 0;  // (its time is answered once: again later, it would tell of a slower network than it is)
}
void Net::lacks(Peer &p) {  // what came has holes: which
    u32 v[128];
    size_t n = 0;
    u32 at = p.got;
    std::vector<std::pair<s32, u32>> have;  // (in the stream's order, which goes round)
    for (const auto &[from, d] : p.early) have.push_back({(s32)(from - p.got), (u32)d.size()});
    std::sort(have.begin(), have.end());
    for (const auto &[from, size] : have) {
        if ((s32)(p.got + (u32)from - at) > 0 && n < 128) v[n++] = at, v[n++] = p.got + (u32)from;
        if ((s32)(p.got + (u32)from + size - at) > 0) at = p.got + (u32)from + size;
    }
    u8 b[sizeof(Head) + sizeof v];
    const Head h = {k_mark, p.id, p.sent, p.got, (u16)(n * 4), 2, (u32)(u64)(net_seconds() * 1000), p.echo};
    memcpy(b, &h, sizeof h), memcpy(b + sizeof h, v, n * 4);
    localplay::send(p.addr, b, sizeof h + n * 4);
    p.said = net_seconds(), p.owe = false, p.echo = 0;  // (its time is answered once: again later, it would tell of a slower network than it is)
}
void Net::fill(Peer &p, const u8 *b, size_t n) {  // those, again: each once in the time an answer takes
    const double now = net_seconds(), wait = p.trip * 1.25 + 0.004;
    const u32 out = p.sent - p.acked;
    p.again.erase(p.again.begin(), p.again.lower_bound(p.acked));
    bool any = false;
    for (; n >= 8; b += 8, n -= 8) {
        const u32 to = std::min(ld<u32>(b + 4) - p.acked, out);
        for (u32 x = ld<u32>(b) - p.acked; x < to; x += (u32)k_piece) {
            double &when = p.again[p.acked + x];
            if (now - when < wait) continue;
            when = now, any = true;
            datagram(p, p.acked + x, std::min<size_t>(k_piece, to - x));
        }
    }
    if (any && now - p.cut > p.trip * 2) p.window = std::max<u32>(p.window * 7 / 8, 48 << 10), p.cut = now;
}
void Net::push(Peer &p) {
    const double now = net_seconds(), again = std::clamp(p.trip * 2 + 0.01, 0.02, 0.5);
    const u32 all = p.acked + (u32)p.out.size();
    if (p.out.size() <= k_small) {  // little: all of it together, again and again (by a time of its own: what else is said meanwhile doesn't count)
        if (all != p.sent || (!p.out.empty() && now - p.fed > std::min(again, 0.1))) p.sent = all, p.fed = now, datagram(p, p.acked, p.out.size());
    } else {
        if (p.repeats >= 3 || now - p.moved > again) {  // one was lost
            datagram(p, p.acked, std::min(k_piece, p.out.size()));
            p.window = std::max<u32>(p.window / 2, 8 << 10), p.repeats = -20;
            if (now - p.moved > again) p.sent = p.acked + (u32)std::min(k_piece, p.out.size()), p.moved = now;
        }
        while (p.sent != all && p.sent - p.acked < p.window) {
            const size_t n = std::min<size_t>(k_piece, all - p.sent);
            datagram(p, p.sent, n), p.sent += (u32)n;
        }
    }
    if (p.owe && !p.early.empty()) lacks(p);
    else if (p.owe || now - p.said > 0.25) datagram(p, p.sent, 0);
}
void Net::take(u32 from, const std::vector<u8> &d) {
    Head h;
    if (d.size() < sizeof h) return;
    memcpy(&h, d.data(), sizeof h);
    if (h.mark != k_mark || d.size() != sizeof h + h.size) return;
    Peer *p = nullptr;
    for (auto &[n, q] : peers)
        if (q.addr == from && q.id == h.id) p = &q;
    const double now = net_seconds();
    if (!p) {
        if (!hosting || (h.flags & 1) || h.at || h.got) return;  // (only one that begins)
        Peer q;
        q.addr = from, q.id = h.id, q.moved = now;
        p = &(peers[count++] = q);
    }
    if (p->gone) return;
    p->heard = now, p->answered = true;
    if (h.flags & 1) return void(p->gone = true);
    if (h.time) p->echo = h.time;
    if (h.echo) {
        const double t = ((u32)(u64)(now * 1000) - h.echo) / 1000.0;
        if (t < 2) p->trip += (t - p->trip) / 8;
    }
    const u32 fresh = h.got - p->acked;
    if (fresh && fresh <= p->out.size()) {
        p->out.erase(p->out.begin(), p->out.begin() + fresh);
        p->acked += fresh, p->moved = now, p->repeats = 0;
        if ((s32)(p->sent - p->acked) < 0) p->sent = p->acked;
        p->window = std::min<u32>(p->window + 2400 + fresh / 8, 256 << 10);
    } else if (!fresh && !h.size && p->sent != p->acked) {
        p->repeats++;
    }
    if (h.flags & 2) return fill(*p, d.data() + sizeof h, h.size);
    if (!h.size) return;
    p->owe = true;
    u32 at = h.at;
    const u8 *b = d.data() + sizeof h;
    size_t n = h.size;
    const u32 known = p->got - at;
    if ((s32)known > 0) {  // (its beginning, or all of it, was here already)
        if (known >= n) return;
        b += known, n -= known, at = p->got;
    }
    if (at != p->got) {
        if (p->early.size() < 400) p->early[at] = std::vector<u8>(b, b + n);
        return;
    }
    p->in.insert(p->in.end(), b, b + n), p->got += (u32)n;
    while (!p->early.empty()) {
        bool any = false;
        for (auto it = p->early.begin(); it != p->early.end();) {
            const s32 past = (s32)(p->got - it->first);
            if (past < 0) {
                ++it;
                continue;
            }
            if ((size_t)past < it->second.size()) p->in.insert(p->in.end(), it->second.begin() + past, it->second.end()), p->got += (u32)(it->second.size() - (size_t)past), any = true;
            it = p->early.erase(it);
        }
        if (!any) break;
    }
}
void Net::poll() {
    if (!on) return;
    for (;;) {
        std::pair<u32, std::vector<u8>> d;
        {
            std::lock_guard<std::mutex> lk(g_mutex);
            if (g_in.empty()) break;
            d = std::move(g_in.front());
            g_in.pop_front();
        }
        take(d.first, d.second);
    }
    for (auto &[n, p] : peers) {
        size_t at = 0;  // whole messages
        while (p.in.size() - at >= 4) {
            const u32 h = ld<u32>(p.in.data() + at), size = h & 0xffffff;
            if (p.in.size() - at - 4 < size) break;
            msgs.push_back({n, (u8)(h >> 24), std::vector<u8>(p.in.begin() + (long)at + 4, p.in.begin() + (long)(at + 4 + size))});
            at += 4 + size;
        }
        if (at) p.in.erase(p.in.begin(), p.in.begin() + (long)at);
        if (!p.gone && net_seconds() - p.heard > patience) drop(n), log("[net] nothing heard of %d for %.0f seconds\n", n, patience);
        if (!p.gone) push(p);
    }
}
bool Net::wait(int ms) {
    if (!on) return false;
    std::unique_lock<std::mutex> lk(g_mutex);
    return g_came.wait_for(lk, std::chrono::milliseconds(ms), [] { return !g_in.empty(); });
}
bool Net::next(Msg &m) {
    if (msgs.empty()) return false;
    m = std::move(msgs.front());
    msgs.pop_front();
    return true;
}
void Net::send(int n, u8 type, const void *d, size_t size) {
    auto it = peers.find(n);
    if (it == peers.end() || it->second.gone) return;
    Peer &p = it->second;
    const u32 h = (u32)type << 24 | (u32)size;
    if (p.out.empty()) p.moved = net_seconds();
    p.out.insert(p.out.end(), (const u8 *)&h, (const u8 *)&h + 4), p.out.insert(p.out.end(), (const u8 *)d, (const u8 *)d + size);
}
bool Net::alive(int n) const {
    auto it = peers.find(n);
    return it != peers.end() && !it->second.gone;
}
bool Net::answered(int n) const {
    auto it = peers.find(n);
    return it != peers.end() && it->second.answered;
}
void Net::drop(int n) {
    auto it = peers.find(n);
    if (it == peers.end()) return;
    if (it->second.gone) return;
    it->second.gone = true;
    for (int i = 0; i < 3; i++) datagram(it->second, it->second.acked, 0);  // (one may be lost, and the other side would wait)
}
void Net::drop_all() {
    for (const auto &[n, p] : peers) drop(n);
}
double Net::round_trip(int n) const {
    auto it = peers.find(n);
    return it == peers.end() ? 0 : it->second.trip;
}
std::string Net::state() const {
    std::string s;
    char t[200];
    for (const auto &[n, p] : peers) {
        if (p.gone) continue;
        const double now = net_seconds();
        snprintf(t, sizeof t, "%d: %u to go (%u sent), %u come, %u early, %.0f ms there and back, heard %.2f s ago, said %.2f, moved %.2f, window %u; ", n, (u32)p.out.size(), p.sent - p.acked,
                 p.got, (u32)p.early.size(), p.trip * 1000, now - p.heard, now - p.said, now - p.moved, p.window);
        s += t;
    }
    return s;
}
size_t Net::waiting(int n) const {
    auto it = peers.find(n);
    return it == peers.end() ? 0 : it->second.out.size();
}

}  // namespace gbx
