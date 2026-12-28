// Messages between consoles, in order and none lost, over the datagrams of a Switch's own link to others (localplay.h: the local wireless,
// or the network they are on; the PC's runner has one of its own). What is sent and not yet known to have arrived goes again
// with each new message while it is little (the buttons of a few frames), so that a lost datagram costs nothing.
#pragma once
#include "common.h"

#include <deque>
#include <map>
#include <memory>

namespace gbx {

struct Net {
    enum { OFF, WIRELESS, NETWORK };
    struct Room {
        std::string name;     // who made it
        std::string what;     // the game there
        u32 kind = 0, players = 0, most = 0, extra = 0;
        u32 addr = 0, token = 0;
        // of late: made by itself, because the game there asked for the cable; whose; and its game's family (the versions of one that link)
        bool by_itself = false, busy = false;  // (busy: they have played for a while: nobody goes there by itself any more)
        u32 id = 0, family = 0;
        std::vector<u8> advert;
    };
    struct Msg {
        int from;
        u8 type;
        std::vector<u8> d;
    };

    ~Net() { close(); }
    bool open(int how);       // (what it can't is in the log)
    void close();
    bool is_open() const { return on; }
    int way() const { return how; }   // the last one opened

    bool host(const Room &r);  // others find it (its name, what, kind, players, most, extra)
    void update(const Room &r);
    void unhost();
    void alone();                     // out of any room, its own or another's; still open
    std::vector<Room> rooms();        // heard lately; asking is what keeps the looking on
    int join(const Room &r);          // the host's number, or -1

    void poll();                      // sends and receives: often
    bool wait(int ms);                // until something arrives, at most so long
    bool next(Msg &m);
    void send(int peer, u8 type, const void *d, size_t n);
    void send(int peer, u8 type, const std::vector<u8> &d) { send(peer, type, d.data(), d.size()); }
    bool alive(int peer) const;
    bool answered(int peer) const;      // anything heard of it, ever
    void drop(int peer);
    void drop_all();
    std::string state() const;          // for the log: how the streams go
    double round_trip(int peer) const;  // seconds
    size_t waiting(int peer) const;     // bytes not known to have arrived
    double patience = 5;                // seconds without a word from one that is gone

  private:
    struct Peer {
        u32 addr = 0, id = 0;
        std::vector<u8> out, in;       // not yet acknowledged, from `acked`; arrived in order and not yet whole messages
        u32 acked = 0, sent = 0, got = 0;
        std::map<u32, std::vector<u8>> early;
        std::map<u32, double> again;   // pieces it said it lacks, and when they went again
        double heard = 0, said = 0, fed = 0, moved = 0, trip = 0.01, cut = 0;
        u32 window = 24 << 10, echo = 0;
        int repeats = 0;
        bool owe = false, gone = false, answered = false;
    };
    bool on = false, hosting = false, joined = false;
    int how = OFF;
    Room mine;
    std::map<int, Peer> peers;
    std::deque<Msg> msgs;
    int count = 0;
    void take(u32 from, const std::vector<u8> &d);
    void datagram(Peer &p, u32 from, size_t n);
    void push(Peer &p);
    void lacks(Peer &p);
    void fill(Peer &p, const u8 *b, size_t n);
};

double net_seconds();
std::vector<u8> pack(const std::vector<u8> &v);    // its runs of zeros made short
bool unpack(const u8 *p, size_t n, std::vector<u8> &out);

// for messages
struct Put {
    std::vector<u8> v;
    template <class T> Put &operator<<(const T &x) { return v.insert(v.end(), (const u8 *)&x, (const u8 *)&x + sizeof x), *this; }
    Put &str(const std::string &s) { return *this << (u8)std::min<size_t>(s.size(), 255), v.insert(v.end(), s.begin(), s.begin() + (long)std::min<size_t>(s.size(), 255)), *this; }
    Put &block(const std::vector<u8> &b) { return *this << (u32)b.size(), v.insert(v.end(), b.begin(), b.end()), *this; }
};
struct Take {
    const u8 *p, *end;
    bool ok = true;
    explicit Take(const std::vector<u8> &v) : p(v.data()), end(v.data() + v.size()) {}
    template <class T> T get() {
        T x{};
        if ((size_t)(end - p) < sizeof x) return ok = false, p = end, x;
        memcpy(&x, p, sizeof x), p += sizeof x;
        return x;
    }
    std::string str() {
        const size_t n = get<u8>();
        if ((size_t)(end - p) < n) return ok = false, "";
        p += n;
        return std::string((const char *)p - n, n);
    }
    std::vector<u8> block() {
        const size_t n = get<u32>();
        if ((size_t)(end - p) < n) return ok = false, std::vector<u8>();
        p += n;
        return std::vector<u8>(p - n, p);
    }
};

}  // namespace gbx
