// nwm::UDS, the 3DS's local wireless play, over the host's link to other consoles (localplay.h): a room one console hosts, found by
// the others, up to 16 consoles in it, and the game's datagrams between them on numbered channels.
//
// A 3DS does this with 802.11 frames of its own. Nothing here is on the air in that form: this only plays with other consoles running
// the same code, never with a real 3DS. What the game sees is kept as a 3DS gives it (3dbrew's NWM_UDS pages, libctru's uds.h): the
// beacons it scans for carry the room's NetworkInfo and its players in the tags a 3DS's beacons have, and the "encrypted" tags come
// back through DecryptBeaconData, so they hold the players as they are.
//
// Between consoles (datagrams, all starting "UDS" 1 and a type):
//   JOIN   a console to a host: let me in. Sent until NODES answers.
//   NODES  a host to each console in its room, at every change and four times a second: your number, and everyone's NodeInfo and address
//   REJECT a host: no (full, closed, another game)
//   DATA   any console to another: source and destination node, channel, flags, the game's bytes. Straight to its address, not through
//          the host
//   LEAVE  a console to its host;  CLOSE  a host to a console (ejected, or the room is gone);  PING  a console to its host
// A console not heard from for 6 seconds is gone.
//
// With no link (localplay::available false) this service isn't registered at all: misc.cpp's small one, a 3DS with nobody around, is.
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#include "../loader.h"
#include "../localplay.h"
#include "../service.h"
#include "services.h"

// The host's link (localplay.h): none, unless a port provides one
namespace localplay {
__attribute__((weak)) bool available() { return false; }
__attribute__((weak)) bool start(Receiver) { return false; }
__attribute__((weak)) void stop() {}
__attribute__((weak)) void identity(uint64_t *seed, uint16_t name[10], uint8_t mac[6]) {
    static const uint8_t k_mac[6] = {0x40, 0xF4, 0x07, 0x12, 0x34, 0x56};
    *seed = 0;
    memset(name, 0, 20);
    memcpy(mac, k_mac, 6);
}
__attribute__((weak)) bool host(uint32_t, int, const uint8_t *, size_t) { return false; }
__attribute__((weak)) void set_advert(const uint8_t *, size_t) {}
__attribute__((weak)) void unhost() {}
__attribute__((weak)) size_t scan(uint32_t, Found *, size_t) { return 0; }
__attribute__((weak)) bool join(const Found &, uint32_t *) { return false; }
__attribute__((weak)) void leave() {}
__attribute__((weak)) bool send(uint32_t, const uint8_t *, size_t) { return false; }
__attribute__((weak)) int began() { return 0; }
__attribute__((weak)) const char *began_words() { return ""; }
}  // namespace localplay

namespace kernel {
namespace {

// results: module UDS (68)
constexpr u32 err(u32 desc, u32 summary, u32 level) { return desc | 68u << 10 | summary << 21 | level << 27; }
constexpr u32 ERR_NOT_INITIALIZED = err(1016, 10, 25);
constexpr u32 ERR_NOT_FOUND = err(1018, 8, 25);
constexpr u32 ERR_WRONG_STATUS = err(490, 5, 25);
constexpr u32 ERR_NOT_NOW = err(1002, 5, 25);
constexpr u32 ERR_BAD_ARGUMENT = err(1002, 8, 28);
constexpr u32 ERR_TOO_LARGE = err(1001, 8, 28);
constexpr u32 ERR_NO_ROOM = err(1011, 3, 25);
constexpr u32 ERR_TIMEOUT = err(1022, 9, 25);

enum : u32 { NOT_CONNECTED = 3, HOST = 6, CONNECTING = 7, CLIENT = 9 };
enum : u8 { JOIN = 1, NODES = 2, REJECT = 3, DATA = 4, LEAVE = 5, CLOSE = 6, PING = 7, DLPSTATE = 8, DLPHAVE = 9 };
constexpr int MAX_NODES = 16;
constexpr u32 NODE_INFO = 40, NET_INFO = 0x108, APP_DATA_MAX = 200, DATA_MAX = 0x5C6;
constexpr u16 EVERYONE = 0xFFFF;
constexpr u64 TICK_NS = 250000000ull, GONE_NS = 6000000000ull;
constexpr size_t QUEUE_MAX = 256;
// NetworkInfo's fields (libctru's udsNetworkStruct)
enum : u32 { NI_MAC = 0, NI_CHANNEL = 6, NI_INITIALIZED = 8, NI_OUI = 0xC, NI_COMM_ID = 0x10, NI_ID = 0x14, NI_ATTRIBUTES = 0x16,
             NI_NETWORK_ID = 0x18, NI_TOTAL = 0x1C, NI_MAX = 0x1D, NI_APP_SIZE = 0x3F, NI_APP_DATA = 0x40 };
constexpr u8 k_oui[3] = {0x00, 0x1F, 0x32};
constexpr u8 k_magic[4] = {'U', 'D', 'S', 1};

void sha1(const u8 *data, size_t n, u8 out[20]) {
    u32 h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::vector<u8> m(data, data + n);
    m.push_back(0x80);
    while (m.size() % 64 != 56) m.push_back(0);
    for (int i = 7; i >= 0; i--) m.push_back((u8)((u64)n * 8 >> (8 * i)));
    auto rol = [](u32 v, int s) { return v << s | v >> (32 - s); };
    for (size_t at = 0; at < m.size(); at += 64) {
        u32 w[80];
        for (int i = 0; i < 16; i++) w[i] = (u32)m[at + 4 * i] << 24 | (u32)m[at + 4 * i + 1] << 16 | (u32)m[at + 4 * i + 2] << 8 | m[at + 4 * i + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        u32 a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            u32 f, k;
            if (i < 20) f = (b & c) | (~b & d), k = 0x5A827999;
            else if (i < 40) f = b ^ c ^ d, k = 0x6ED9EBA1;
            else if (i < 60) f = (b & c) | (b & d) | (c & d), k = 0x8F1BBCDC;
            else f = b ^ c ^ d, k = 0xCA62C1D6;
            const u32 t = rol(a, 5) + f + e + k + w[i];
            e = d, d = c, c = rol(b, 30), b = a, a = t;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    for (int i = 0; i < 5; i++)
        for (int j = 0; j < 4; j++) out[4 * i + j] = (u8)(h[i] >> (24 - 8 * j));
}

u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
u16 le16at(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
void put16(std::vector<u8> &v, u16 x) { v.push_back((u8)x), v.push_back((u8)(x >> 8)); }
void put32(std::vector<u8> &v, u32 x) { put16(v, (u16)x), put16(v, (u16)(x >> 16)); }
u32 le32at(const u8 *p) { return (u32)le16at(p) | (u32)le16at(p + 2) << 16; }
void put(std::vector<u8> &v, const void *p, size_t n) { v.insert(v.end(), (const u8 *)p, (const u8 *)p + n); }

struct Node {
    bool used = false;
    u8 info[NODE_INFO] = {};  // the game's NodeInfo, its node number filled in
    u32 addr = 0;
    u64 seen = 0;
};

// What a host says about its room to those looking (localplay's advert): version 1, how many players follow, two spare bytes; the first
// 0x40 bytes of NetworkInfo; the game's data; then the players, slot, seed and name each, as many as fit.
std::vector<u8> make_advert(const u8 *net, const Node *nodes) {
    std::vector<u8> a = {1, 0, 0, 0};
    put(a, net, 0x40);
    put(a, net + NI_APP_DATA, std::min<u32>(net[NI_APP_SIZE], APP_DATA_MAX));
    for (int i = 0; i < MAX_NODES; i++) {
        if (!nodes[i].used || a.size() + 29 > localplay::ADVERT_MAX) continue;
        a.push_back((u8)i);
        put(a, nodes[i].info, 28);
        a[1]++;
    }
    return a;
}

// A found room's advert, back into a NetworkInfo and its players. False: not one of ours.
bool read_advert(const localplay::Found &f, u8 *net, Node *nodes) {
    if (f.advert_size < 4 + 0x40 || f.advert[0] != 1) return false;
    memset(net, 0, NET_INFO);
    memcpy(net, f.advert + 4, 0x40);
    const u32 app = net[NI_APP_SIZE];
    size_t at = 4 + 0x40;
    if (app > APP_DATA_MAX || at + app + 29u * f.advert[1] > f.advert_size) return false;
    memcpy(net + NI_APP_DATA, f.advert + at, app);
    at += app;
    for (int i = 0; i < f.advert[1]; i++, at += 29) {
        const int slot = f.advert[at];
        if (slot >= MAX_NODES) return false;
        nodes[slot].used = true;
        memset(nodes[slot].info, 0, NODE_INFO);
        memcpy(nodes[slot].info, f.advert + at + 1, 28);
        nodes[slot].info[0x20] = (u8)(slot + 1);
    }
    return true;
}

// The beacon a 3DS hosting this room would send, from its fixed parameters on: an empty SSID, Nintendo's three kinds of tag.
std::vector<u8> make_beacon(const u8 *net, const Node *nodes) {
    std::vector<u8> b;
    const u64 uptime = now_ns() / 1000;
    for (int i = 0; i < 8; i++) b.push_back((u8)(uptime >> (8 * i)));
    put16(b, 100);     // beacon interval
    put16(b, 0x0431);  // capabilities, as a 3DS's has them
    b.push_back(0), b.push_back(8);
    b.insert(b.end(), 8, 0);
    const u8 dummy[] = {221, 7, 0x00, 0x1F, 0x32, 20, 0x0A, 0x00, 0x00};
    put(b, dummy, sizeof dummy);
    // the room: NetworkInfo from its OUI on, a SHA-1 of this tag's body (with the hash as zeros), the game's data
    const u32 app = std::min<u32>(net[NI_APP_SIZE], APP_DATA_MAX);
    std::vector<u8> body(net + NI_OUI, net + NI_OUI + 0x1F);
    body.insert(body.end(), 20, 0);
    body.push_back((u8)app);
    put(body, net + NI_APP_DATA, app);
    u8 hash[20];
    sha1(body.data(), body.size(), hash);
    memcpy(body.data() + 0x1F, hash, 20);
    b.push_back(221), b.push_back((u8)body.size());
    put(b, body.data(), body.size());
    // the players: an MD5 (unchecked here), who is in, then each as seed, name and node number, big-endian. A 3DS encrypts this.
    const int max = std::clamp<int>(net[NI_MAX], 1, MAX_NODES);
    std::vector<u8> players(0x12 + 0x1E * max);
    u16 mask = 0;
    for (int i = 0; i < max; i++) {
        if (!nodes[i].used) continue;
        mask |= 1 << i;
        u8 *p = players.data() + 0x12 + 0x1E * i;
        for (int k = 0; k < 8; k++) p[k] = nodes[i].info[7 - k];
        for (int k = 0; k < 10; k++) p[8 + 2 * k] = nodes[i].info[9 + 2 * k], p[9 + 2 * k] = nodes[i].info[8 + 2 * k];
        p[0x1C] = 0, p[0x1D] = (u8)(i + 1);
    }
    players[0x10] = (u8)(mask >> 8), players[0x11] = (u8)mask;
    const size_t first = std::min<size_t>(players.size(), 0xFA);
    b.push_back(221), b.push_back((u8)(4 + first));
    put(b, k_oui, 3), b.push_back(24);
    put(b, players.data(), first);
    if (players.size() > first) {
        b.push_back(221), b.push_back((u8)(4 + players.size() - first));
        put(b, k_oui, 3), b.push_back(25);
        put(b, players.data() + first, players.size() - first);
    }
    return b;
}

struct Uds;
Uds *g_uds;
// Download Play's part in a room (below): a console in or out of the host's room, the host's tick, its two datagrams
void dlp_joined(int slot);
void dlp_left(int slot);
void dlp_tick();
void dlp_packet(u32 from, u8 type, const u8 *b, size_t n);

struct Uds : Service {
    using Service::Service;
    struct Packet {
        u16 src;
        std::vector<u8> data;
    };
    struct Bind {
        u32 id;
        u8 channel;
        u16 node;
        std::shared_ptr<Event> event;
        std::deque<Packet> queue;
    };

    std::shared_ptr<Event> status_event = make_event(ONESHOT, "uds status");
    bool initialized = false, link_up = false;
    bool link_stale = false;  // the room ended from the other side: the link is still on its network until the game's next move
    u32 status = NOT_CONNECTED, reason = 0;
    u16 my_node = 0, changed = 0;
    u8 me[NODE_INFO] = {};  // this console's NodeInfo, node number 0
    u8 my_mac[6] = {};
    u8 net[NET_INFO] = {};
    Node nodes[MAX_NODES];
    std::vector<Bind> binds;
    std::vector<localplay::Found> rooms;  // the last scan's, for ConnectToNetwork
    std::atomic<u32> host_addr{0};
    u64 host_seen = 0;
    u32 generation = 0;  // (a tick of an earlier room does nothing)
    std::atomic<int> join_answer{0};  // while connecting: 0 none yet, 1 in, 2 refused
    std::mutex join_mutex;
    std::condition_variable join_cv;
    u64 sent = 0, received = 0, dropped = 0;

    int max_nodes() const { return std::clamp<int>(net[NI_MAX], 1, MAX_NODES); }
    u16 mask() const {
        u16 m = 0;
        for (int i = 0; i < MAX_NODES; i++) m |= nodes[i].used << i;
        return m;
    }
    int total() const { return __builtin_popcount(mask()); }
    u32 key() const { return be32(net + NI_COMM_ID); }

    static void on_packet(uint32_t from, const uint8_t *data, size_t size) {
        if (size < 5 || memcmp(data, k_magic, 4)) return;
        Lock lk(kmutex);
        g_uds->packet(from, data[4], data + 5, size - 5);
        schedule_async();
    }

    void send(u32 to, u8 type, const std::vector<u8> &body = {}) {
        if (!to) return;
        std::vector<u8> p(k_magic, k_magic + 4);
        p.push_back(type);
        put(p, body.data(), body.size());
        localplay::send(to, p.data(), p.size());
    }

    // (host) everyone in the room told who is in it, and those looking
    void tell_nodes() {
        net[NI_TOTAL] = (u8)total();
        for (int c = 1; c < MAX_NODES; c++) {
            if (!nodes[c].used) continue;
            std::vector<u8> b;
            put16(b, (u16)(c + 1));
            b.push_back((u8)max_nodes()), b.push_back((u8)total());
            b.push_back((u8)total());
            for (int i = 0; i < MAX_NODES; i++) {
                if (!nodes[i].used) continue;
                b.push_back((u8)i);
                put(b, nodes[i].info, NODE_INFO);
                put32(b, nodes[i].addr);
            }
            send(nodes[c].addr, NODES, b);
        }
    }
    void advertise() {
        net[NI_TOTAL] = (u8)total();
        const std::vector<u8> a = make_advert(net, nodes);
        localplay::set_advert(a.data(), a.size());
    }

    void changed_now(u16 bits) {
        changed |= bits;
        status_event->signal();
    }

    // (host) a console out of the room
    void remove_node(int slot, const char *why) {
        if (slot <= 0 || slot >= MAX_NODES || !nodes[slot].used) return;
        LOG("[uds] node %d left the room (%s)\n", slot + 1, why);
        nodes[slot] = Node{};
        dlp_left(slot);
        changed_now((u16)(1 << slot));
        tell_nodes();
        advertise();
    }

    // Out of any room: nobody around, the game's binds woken to find that out
    void reset(u32 why) {
        generation++;
        status = NOT_CONNECTED, reason = why;
        for (auto &n : nodes) n = Node{};
        host_addr = 0;
        for (auto &b : binds) b.event->signal();
        binds.clear();
        changed = 0;
        status_event->signal();
        if (sent || received) LOG("[uds] the room's datagrams: %llu sent, %llu received, %llu dropped (queue full)\n", (unsigned long long)sent, (unsigned long long)received, (unsigned long long)dropped);
        sent = received = dropped = 0;
    }

    void tick(u32 gen) {
        if (gen != generation || (status != HOST && status != CLIENT)) return;
        const u64 now = now_ns();
        if (status == HOST) {
            for (int i = 1; i < MAX_NODES; i++)
                if (nodes[i].used && now - nodes[i].seen > GONE_NS) remove_node(i, "not heard from");
            tell_nodes();
            dlp_tick();
        } else {
            send(host_addr, PING);
            if (now - host_seen > GONE_NS) {
                LOG("[uds] the host isn't heard from: the room is lost\n");
                link_stale = true;
                reset(4);
                return;
            }
        }
        add_timeout(now + TICK_NS, [this, gen] { tick(gen); });
    }
    void start_ticking() {
        const u32 gen = ++generation;
        add_timeout(now_ns() + TICK_NS, [this, gen] { tick(gen); });
    }

    int slot_of(u32 addr) const {
        for (int i = 0; i < MAX_NODES; i++)
            if (nodes[i].used && nodes[i].addr == addr) return i;
        return -1;
    }

    // (lock held, the link's thread) a datagram from another console
    void packet(u32 from, u8 type, const u8 *b, size_t n) {
        switch (type) {
        case JOIN: {
            if (status != HOST || n < 6 + NODE_INFO) return;
            int slot = slot_of(from);
            if (slot < 0) {
                const bool closed = net[NI_ATTRIBUTES + 1] & 2;  // (the game stopped taking players)
                if (b[0] != 1 || memcmp(b + 1, net + NI_COMM_ID, 5) || closed) {
                    LOG("[uds] a console asked to join and was refused (%s)\n", b[0] != 1 ? "as a spectator: not done here" : closed ? "the room is closed" : "another game");
                    send(from, REJECT);
                    return;
                }
                for (int i = 1; i < max_nodes() && slot < 0; i++)
                    if (!nodes[i].used) slot = i;
                if (slot < 0) {
                    LOG("[uds] a console asked to join: the room is full\n");
                    send(from, REJECT);
                    return;
                }
                Node &nd = nodes[slot];
                nd.used = true;
                memcpy(nd.info, b + 6, NODE_INFO);
                nd.info[0x20] = (u8)(slot + 1), nd.info[0x21] = 0;
                nd.addr = from;
                LOG("[uds] node %d joined the room (%d of %d)\n", slot + 1, total(), max_nodes());
                changed_now((u16)(1 << slot));
                advertise();
                dlp_joined(slot);
            }
            nodes[slot].seen = now_ns();
            tell_nodes();
            break;
        }
        case NODES: {
            if ((status != CONNECTING && status != CLIENT) || from != host_addr || n < 5) return;
            const u16 mine = le16at(b);
            const int count = b[4];
            if (!mine || mine > MAX_NODES || n < 5 + (size_t)count * (1 + NODE_INFO + 4)) return;
            const u16 before = mask();
            Node fresh[MAX_NODES];
            const u8 *p = b + 5;
            for (int i = 0; i < count; i++, p += 1 + NODE_INFO + 4) {
                if (p[0] >= MAX_NODES) return;
                Node &nd = fresh[p[0]];
                nd.used = true;
                memcpy(nd.info, p + 1, NODE_INFO);
                nd.addr = le32at(p + 1 + NODE_INFO);
            }
            if (!fresh[mine - 1].used) return;
            fresh[0].addr = from;
            u16 diff = 0;
            for (int i = 0; i < MAX_NODES; i++) {
                if (fresh[i].used != nodes[i].used || memcmp(fresh[i].info, nodes[i].info, NODE_INFO)) diff |= 1 << i;
                nodes[i] = fresh[i];
            }
            net[NI_MAX] = b[2], net[NI_TOTAL] = b[3];
            host_seen = now_ns();
            if (status == CONNECTING) {
                my_node = mine;
                status = CLIENT, reason = 1;
                LOG("[uds] in the room as node %u (%d of %d)\n", mine, total(), max_nodes());
                changed_now(mask());
                join_answer = 1;
                join_cv.notify_all();
            } else if (diff) {
                LOG("[uds] the room's players changed: %04x -> %04x\n", before, mask());
                changed_now(diff);
            }
            break;
        }
        case REJECT:
            if (status == CONNECTING && from == host_addr) {
                join_answer = 2;
                join_cv.notify_all();
            }
            break;
        case DATA: {
            if ((status != HOST && status != CLIENT) || n < 6) return;
            const u16 src = le16at(b), dst = le16at(b + 2);
            const u8 channel = b[4];
            if (!src || src > MAX_NODES || src == my_node || !nodes[src - 1].used) return;
            if (dst != my_node && dst != EVERYONE && !(b[5] & 2)) return;
            nodes[src - 1].seen = now_ns();
            if (src == 1) host_seen = nodes[0].seen;
            received++;
            for (auto &bd : binds) {
                if (bd.channel != channel || (bd.node != EVERYONE && bd.node != src)) continue;
                if (bd.queue.size() >= QUEUE_MAX) bd.queue.pop_front(), dropped++;
                bd.queue.push_back({src, std::vector<u8>(b + 6, b + n)});
                bd.event->signal();
            }
            break;
        }
        case DLPSTATE:
        case DLPHAVE:
            dlp_packet(from, type, b, n);
            break;
        case PING:
            if (status == HOST)
                if (const int s = slot_of(from); s > 0) nodes[s].seen = now_ns();
            break;
        case LEAVE:
            if (status == HOST) remove_node(slot_of(from), "it said so");
            break;
        case CLOSE:
            if ((status == CLIENT || status == CONNECTING) && from == host_addr) {
                LOG("[uds] the host closed the room, or put this console out of it\n");
                if (status == CONNECTING) {
                    join_answer = 2;
                    join_cv.notify_all();
                    return;
                }
                link_stale = true;
                reset(4);
            }
            break;
        }
    }

    // (lock held, a guest thread) Local play started by Download Play (below), which gives no NodeInfo: this console's own seed
    // and name, or the name the game gave
    void bring_up(Lock &lk, const u16 *fallback_name) {
        u64 seed = 0;
        u16 name[10] = {};
        localplay::identity(&seed, name, my_mac);
        memset(me, 0, NODE_INFO);
        for (int i = 0; i < 8; i++) me[i] = (u8)(seed >> (8 * i));
        const u16 *nm = name[0] ? name : fallback_name;
        for (int i = 0; i < 10; i++) me[8 + 2 * i] = (u8)nm[i], me[9 + 2 * i] = (u8)(nm[i] >> 8);
        if (!link_up) {
            bool up = false;
            run_blocked(lk, [&] { up = localplay::start(on_packet); });
            link_up = up;
            LOG("[uds] local play started for Download Play%s\n", up ? "" : ": no link to other consoles (the game will find nobody)");
        }
        initialized = true;
        if (status == NOT_CONNECTED) reason = 0, my_node = 0, changed = 0;
    }

    // (lock held, a guest thread) the link off whatever network it was left on
    void settle_link(Lock &lk) {
        if (!link_stale) return;
        link_stale = false;
        run_blocked(lk, [] { localplay::leave(); });
    }

    u32 begin_hosting(IPC &ipc, const u8 *info, u32 info_size) {
        if (status != NOT_CONNECTED) return ERR_WRONG_STATUS;
        settle_link(*ipc.lk);
        memset(net, 0, NET_INFO);
        memcpy(net, info, std::min(info_size, NET_INFO));
        if (net[NI_MAX] < 2 || net[NI_MAX] > MAX_NODES || net[NI_APP_SIZE] > APP_DATA_MAX) {
            LOG("[uds] a room for %u consoles with %u bytes of its own: not hosted\n", net[NI_MAX], net[NI_APP_SIZE]);
            return ERR_BAD_ARGUMENT;
        }
        memcpy(net + NI_MAC, my_mac, 6);
        if (!net[NI_CHANNEL]) net[NI_CHANNEL] = 11;
        net[NI_INITIALIZED] = 1;
        memcpy(net + NI_OUI, k_oui, 3);
        net[NI_OUI + 3] = 21;
        for (auto &n : nodes) n = Node{};
        nodes[0].used = true;
        memcpy(nodes[0].info, me, NODE_INFO);
        nodes[0].info[0x20] = 1;
        net[NI_TOTAL] = 1;
        const std::vector<u8> advert = make_advert(net, nodes);
        const u32 k = key();
        const int max = max_nodes();
        bool made = false;
        run_blocked(*ipc.lk, [&] { made = localplay::host(k, max, advert.data(), advert.size()); });
        // (a room nobody can find is still a room to the game: it waits in it, as on a 3DS with nobody around)
        LOG("[uds] hosting a room for %d (game %08x, id %u, %u bytes of its own)%s\n", max, k, net[NI_ID], net[NI_APP_SIZE],
            made ? "" : ": the link couldn't make it, so no other console will find it");
        status = HOST, reason = 1;
        my_node = 1;
        changed_now(1);
        start_ticking();
        return 0;
    }

    u32 connect(IPC &ipc, const u8 *info, u32 info_size, u32 type) {
        if (status != NOT_CONNECTED) return ERR_WRONG_STATUS;
        settle_link(*ipc.lk);
        const localplay::Found *room = nullptr;
        u8 found_net[NET_INFO];
        for (const auto &r : rooms) {
            Node unused[MAX_NODES];
            if (read_advert(r, found_net, unused) && info_size >= 6 && !memcmp(found_net + NI_MAC, info + NI_MAC, 6)) room = &r;
        }
        if (!room || type != 1) {
            LOG("[uds] connect: %s\n", !room ? "that room isn't among the ones found" : "as a spectator: not done here");
            return ERR_TIMEOUT;
        }
        Node unused[MAX_NODES];
        read_advert(*room, net, unused);
        const localplay::Found target = *room;
        std::vector<u8> ask = {1};
        put(ask, net + NI_COMM_ID, 5);
        put(ask, me, NODE_INFO);
        status = CONNECTING, reason = 0;
        join_answer = 0;
        host_addr = 0;
        LOG("[uds] connecting to a room (game %08x, %u of %u in it)\n", key(), net[NI_TOTAL], net[NI_MAX]);
        bool on_network = false;
        run_blocked(*ipc.lk, [&] {
            u32 addr = 0;
            on_network = localplay::join(target, &addr);
            if (!on_network) return;
            host_addr = addr;
            // (asked again until answered: a datagram can be lost, and the host's side of a new link can take a moment)
            std::unique_lock<std::mutex> l(join_mutex);
            for (int i = 0; i < 40 && !join_answer; i++) {
                std::vector<u8> p(k_magic, k_magic + 4);
                p.push_back(JOIN);
                put(p, ask.data(), ask.size());
                localplay::send(addr, p.data(), p.size());
                join_cv.wait_for(l, std::chrono::milliseconds(125), [&] { return join_answer != 0; });
            }
            if (join_answer != 1) localplay::leave();
        });
        if (status != CLIENT) {
            LOG("[uds] connect: %s\n", !on_network ? "the link couldn't get on that room's network" : join_answer == 2 ? "the host said no" : "the host never answered");
            status = NOT_CONNECTED;
            host_addr = 0;
            for (auto &n : nodes) n = Node{};
            return ERR_TIMEOUT;
        }
        start_ticking();
        return 0;
    }

    void handle(IPC &ipc) override {
        switch (ipc.cmd()) {
        case 0x0001:    // Initialize (before the version was part of it)
        case 0x001B: {  // InitializeWithVersion(shared memory size, NodeInfo, version, shared memory)
            for (int i = 0; i < 10; i++) {
                const u32 w = ipc[2 + i];
                memcpy(me + 4 * i, &w, 4);
            }
            // every console here has the same 3DS inside, seed and name: the port's own instead, so the game can tell two players apart
            u64 seed = 0;
            u16 name[10] = {};
            localplay::identity(&seed, name, my_mac);
            if (seed)
                for (int i = 0; i < 8; i++) me[i] = (u8)(seed >> (8 * i));
            if (name[0])
                for (int i = 0; i < 10; i++) me[8 + 2 * i] = (u8)name[i], me[9 + 2 * i] = (u8)(name[i] >> 8);
            me[0x20] = me[0x21] = 0;
            if (!link_up) {
                bool up = false;
                run_blocked(*ipc.lk, [&] { up = localplay::start(on_packet); });
                link_up = up;
                LOG("[uds] local play started%s\n", up ? "" : ": no link to other consoles (the game will find nobody)");
            }
            initialized = true;
            status = NOT_CONNECTED, reason = 0, my_node = 0, changed = 0;
            ipc.ok(1, 2);
            ipc.handles(2, {status_event});
            break;
        }
        case 0x0003:  // Shutdown
            if (status != NOT_CONNECTED) {
                if (status == HOST)
                    for (int i = 1; i < MAX_NODES; i++) send(nodes[i].addr, CLOSE);
                else
                    send(host_addr, LEAVE);
                reset(0);
            }
            if (link_up) {
                link_up = link_stale = false;
                run_blocked(*ipc.lk, [] { localplay::stop(); });
                LOG("[uds] local play ended\n");
            }
            initialized = false;
            ipc.ok();
            break;
        case 0x0004: {  // BeginHostingNetwork, the older form: NetworkInfo's first 0x3C bytes in the request
            u8 info[0x3C];
            for (int i = 0; i < 15; i++) {
                const u32 w = ipc[1 + i];
                memcpy(info + 4 * i, &w, 4);
            }
            ipc.result(begin_hosting(ipc, info, sizeof info));
            break;
        }
        case 0x001D:  // BeginHostingNetwork(passphrase size, NetworkInfo, passphrase)
            ipc.result(begin_hosting(ipc, gptr(ipc[3]), NET_INFO));
            break;
        case 0x0005: {  // EjectClient(node)
            const u16 node = (u16)ipc[1];
            if (node == 1) {
                ipc.result(ERR_BAD_ARGUMENT);
                break;
            }
            if (status != HOST) {
                ipc.result(ERR_NOT_NOW);
                break;
            }
            for (int i = 1; i < MAX_NODES; i++) {
                if (!nodes[i].used || (node != EVERYONE && node != i + 1)) continue;
                for (int k = 0; k < 2; k++) send(nodes[i].addr, CLOSE);
                remove_node(i, "the game put it out");
            }
            ipc.ok();
            break;
        }
        case 0x0006:  // EjectSpectators: there are none
        case 0x0015:  // SetMaxSendDelay
        case 0x0020:  // Flush
        case 0x0021:  // SetProbeResponseParam
        case 0x0022:  // ScanOnConnection
            ipc.ok();
            break;
        case 0x0007: {  // UpdateNetworkAttribute(bits, set or clear): bit 1, no more players
            u16 attributes = (u16)(net[NI_ATTRIBUTES] << 8 | net[NI_ATTRIBUTES + 1]);
            attributes = (ipc[2] & 0xFF) ? (attributes | (u16)ipc[1]) : (attributes & ~(u16)ipc[1]);
            net[NI_ATTRIBUTES] = (u8)(attributes >> 8), net[NI_ATTRIBUTES + 1] = (u8)attributes;
            if (status == HOST) advertise();
            ipc.ok();
            break;
        }
        case 0x0008:  // DestroyNetwork
            if (status != HOST) {
                ipc.result(ERR_WRONG_STATUS);
                break;
            }
            for (int k = 0; k < 2; k++)
                for (int i = 1; i < MAX_NODES; i++) send(nodes[i].addr, CLOSE);
            reset(0);
            run_blocked(*ipc.lk, [] { localplay::unhost(); });
            LOG("[uds] the room is closed\n");
            ipc.ok();
            break;
        case 0x0009: {  // ConnectToNetwork, the older form
            u8 info[0x3C];
            for (int i = 0; i < 15; i++) {
                const u32 w = ipc[1 + i];
                memcpy(info + 4 * i, &w, 4);
            }
            ipc.result(connect(ipc, info, sizeof info, ipc[16] & 0xFF));
            break;
        }
        case 0x001E:  // ConnectToNetwork(1 client / 2 spectator, passphrase size, NetworkInfo, passphrase): back once in, or not
            ipc.result(connect(ipc, gptr(ipc[4]), NET_INFO, ipc[1] & 0xFF));
            break;
        case 0x000A:  // DisconnectNetwork
            if (status == HOST) {
                ipc.result(ERR_WRONG_STATUS);
                break;
            }
            if (status == CLIENT) {
                for (int k = 0; k < 2; k++) send(host_addr, LEAVE);
                reset(0);
                run_blocked(*ipc.lk, [] { localplay::leave(); });
                LOG("[uds] left the room\n");
            } else {
                settle_link(*ipc.lk);
            }
            ipc.ok();
            break;
        case 0x000B: {  // GetConnectionStatus
            u8 s[0x30] = {};
            memcpy(s, &status, 4);
            memcpy(s + 4, &reason, 4);
            memcpy(s + 8, &my_node, 2);
            memcpy(s + 0xA, &changed, 2);
            const bool in = status == HOST || status == CLIENT;
            for (int i = 0; i < MAX_NODES; i++)
                if (in && nodes[i].used) s[0xC + 2 * i] = (u8)(i + 1);
            const u16 m = in ? mask() : 0;
            s[0x2C] = (u8)__builtin_popcount(m);
            s[0x2D] = in ? (u8)max_nodes() : 0;
            memcpy(s + 0x2E, &m, 2);
            changed = 0;  // (the nodes that changed since the game last asked)
            ipc.ok(13);
            for (int i = 0; i < 12; i++) {
                u32 w;
                memcpy(&w, s + 4 * i, 4);
                ipc.set(2 + i, w);
            }
            break;
        }
        case 0x000D: {  // GetNodeInformation(node)
            const u32 node = ipc[1] & 0xFFFF;
            if (!initialized) {
                ipc.result(ERR_NOT_INITIALIZED);
                break;
            }
            if (!node || node > MAX_NODES || !nodes[node - 1].used) {
                ipc.result(ERR_NOT_FOUND);
                break;
            }
            ipc.ok(11);
            for (int i = 0; i < 10; i++) {
                u32 w;
                memcpy(&w, nodes[node - 1].info + 4 * i, 4);
                ipc.set(2 + i, w);
            }
            break;
        }
        case 0x000F: {  // RecvBeaconBroadcastData(size, scan input, game, id, event, mapped buffer): the rooms around, as beacons
            const u32 size = ipc[1], game = ipc[15], desc = ipc[19], buf = ipc[20];
            settle_link(*ipc.lk);
            std::vector<localplay::Found> found(16);
            found.resize(status == NOT_CONNECTED && link_up ? localplay::scan(game, found.data(), found.size()) : 0);
            u32 at = 12, entries = 0;
            std::vector<localplay::Found> kept;
            for (const auto &f : found) {
                u8 n[NET_INFO];
                Node players[MAX_NODES];
                if (!read_advert(f, n, players) || be32(n + NI_COMM_ID) != game) continue;
                const std::vector<u8> beacon = make_beacon(n, players);
                const u32 total = 0x1C + (u32)beacon.size();
                if (at + total > size) break;
                u8 head[0x1C] = {};
                memcpy(head, &total, 4);
                head[5] = n[NI_CHANNEL];
                memcpy(head + 8, n + NI_MAC, 6);
                memcpy(head + 0x14, &total, 4);
                head[0x18] = 0x1C;
                memcpy(gptr(buf + at), head, sizeof head);
                memcpy(gptr(buf + at + 0x1C), beacon.data(), beacon.size());
                at += total;
                entries++;
                kept.push_back(f);
            }
            if (size >= 12) {
                w32(buf, size);
                w32(buf + 4, at);
                w32(buf + 8, entries);
            }
            if (entries != rooms.size()) LOG("[uds] rooms found for game %08x: %u\n", game, entries);
            rooms = std::move(kept);
            ipc.ok(1, 2);
            ipc.set(2, desc);
            ipc.set(3, buf);
            sleep_current(300000000ull, *ipc.lk);  // (a 3DS listens for about this long)
            break;
        }
        case 0x0010: {  // SetApplicationData(size, data): what the room says about itself
            const u32 size = ipc[1];
            if (size > APP_DATA_MAX) {
                ipc.result(ERR_TOO_LARGE);
                break;
            }
            net[NI_APP_SIZE] = (u8)size;
            memcpy(net + NI_APP_DATA, gptr(ipc[3]), size);
            if (status == HOST) advertise();
            ipc.ok();
            break;
        }
        case 0x0011: {  // GetApplicationData(size)
            const u32 have = net[NI_APP_SIZE];
            u32 room = 0;
            const u32 dst = ipc.static_buffer(0, &room);
            ipc.ok(2, 2);
            if (ipc[1] < have || room < have) {
                ipc.set(2, 0);
                ipc.static_desc(3, 0, 0);
                break;
            }
            memcpy(gptr(dst), net + NI_APP_DATA, have);
            ipc.set(2, have);
            ipc.static_desc(3, 0, have);
            break;
        }
        case 0x0012: {  // Bind(bind id, receive buffer size, channel, node): the game's datagrams on that channel, from that node or anyone
            const u32 id = ipc[1];
            const u8 channel = (u8)ipc[3];
            if (!id || !channel) {
                ipc.result(ERR_BAD_ARGUMENT);
                break;
            }
            if (binds.size() >= 16) {
                ipc.result(ERR_NO_ROOM);
                break;
            }
            if (ipc[2] < 0x5F4) {
                ipc.result(ERR_TOO_LARGE);
                break;
            }
            binds.erase(std::remove_if(binds.begin(), binds.end(), [&](const Bind &b) { return b.id == id; }), binds.end());
            binds.push_back({id, channel, (u16)ipc[4], make_event(ONESHOT, "uds bind"), {}});
            LOG("[uds] bind %u: channel %u, node %04x\n", id, channel, (u16)ipc[4]);
            ipc.ok(1, 2);
            ipc.handles(2, {binds.back().event});
            break;
        }
        case 0x0013: {  // Unbind(bind id)
            const u32 id = ipc[1];
            if (!id) {
                ipc.result(ERR_BAD_ARGUMENT);
                break;
            }
            for (auto &b : binds)
                if (b.id == id) b.event->signal();
            binds.erase(std::remove_if(binds.begin(), binds.end(), [&](const Bind &b) { return b.id == id; }), binds.end());
            ipc.ok(5);
            ipc.set(2, id);
            for (int i = 3; i < 6; i++) ipc.set(i, 0);
            break;
        }
        case 0x0014: {  // PullPacket(bind id, size / 4, size): the next datagram, its size (0: none) and who sent it
            const u32 id = ipc[1], max = ipc[3];
            if (status != HOST && status != CLIENT) {
                ipc.result(ERR_NOT_NOW);
                break;
            }
            auto it = std::find_if(binds.begin(), binds.end(), [&](const Bind &b) { return b.id == id; });
            if (it == binds.end()) {
                ipc.result(ERR_NOT_NOW);
                break;
            }
            u32 room = 0;
            const u32 dst = ipc.static_buffer(0, &room);
            u32 n = 0;
            u16 src = 0;
            if (!it->queue.empty()) {
                const Packet &p = it->queue.front();
                if (p.data.size() > max || p.data.size() > room) {
                    ipc.result(ERR_TOO_LARGE);
                    break;
                }
                n = (u32)p.data.size(), src = p.src;
                memcpy(gptr(dst), p.data.data(), n);
                it->queue.pop_front();
            }
            ipc.ok(3, 2);
            ipc.set(2, n);
            ipc.set(3, src);
            ipc.static_desc(4, 0, std::min(room, std::min<u32>(ipc[2], 0x172) << 2));
            break;
        }
        case 0x0017: {  // SendTo(?, node, channel, size / 4, size, flags, data)
            const u16 dst = (u16)ipc[2];
            const u8 channel = (u8)ipc[3], flags = (u8)ipc[6];
            const u32 size = ipc[5], data = ipc[8];
            const bool everyone = dst == EVERYONE || (flags & 2);
            if (status != HOST && status != CLIENT) {
                ipc.result(ERR_NOT_NOW);
                break;
            }
            if (!dst || dst == my_node || (!everyone && (dst > MAX_NODES || !nodes[dst - 1].used))) {
                ipc.result(ERR_NOT_FOUND);
                break;
            }
            if (size > DATA_MAX) {
                ipc.result(ERR_TOO_LARGE);
                break;
            }
            std::vector<u8> p(k_magic, k_magic + 4);
            p.push_back(DATA);
            put16(p, my_node), put16(p, dst);
            p.push_back(channel), p.push_back(flags);
            put(p, gptr(data), size);
            for (int i = 0; i < MAX_NODES; i++) {
                if (!nodes[i].used || i + 1 == my_node || (!everyone && i + 1 != dst)) continue;
                localplay::send(nodes[i].addr, p.data(), p.size());
                sent++;
            }
            ipc.ok();
            break;
        }
        case 0x001A:  // GetChannel
            ipc.ok(2);
            ipc.set(2, status == HOST || status == CLIENT ? net[NI_CHANNEL] : 0);
            break;
        case 0x000E:    // DecryptBeaconData, the older form
        case 0x001F: {  // DecryptBeaconData(NetworkInfo, the first players tag, the second): the players of a room found, as NodeInfos
            const u8 *n = gptr(ipc[2]);
            std::vector<u8> players;
            for (int t = 0; t < 2; t++) {
                const u32 size = ipc[3 + 2 * t] >> 14, ptr = ipc[4 + 2 * t];
                if (size > 4 && size <= 0x100) put(players, gptr(ptr) + 4, size - 4);
            }
            u32 room = 0;
            const u32 dst = ipc.static_buffer(0, &room);
            u8 out[MAX_NODES * NODE_INFO] = {};
            const int max = std::clamp<int>(n[NI_MAX], 0, MAX_NODES);
            const u16 in = players.size() >= 0x12 ? (u16)(players[0x10] << 8 | players[0x11]) : 0;
            for (int i = 0; i < max && players.size() >= 0x12 + 0x1Eu * (i + 1); i++) {
                if (!(in >> i & 1)) continue;
                const u8 *p = players.data() + 0x12 + 0x1E * i;
                u8 *o = out + NODE_INFO * i;
                for (int k = 0; k < 8; k++) o[k] = p[7 - k];
                for (int k = 0; k < 10; k++) o[8 + 2 * k] = p[9 + 2 * k], o[9 + 2 * k] = p[8 + 2 * k];
                o[0x20] = p[0x1D], o[0x21] = p[0x1C];
            }
            memcpy(gptr(dst), out, std::min<u32>(room, sizeof out));
            ipc.ok(1, 2);
            ipc.static_desc(2, 0, std::min<u32>(room, sizeof out));
            break;
        }
        default:
            unimplemented(ipc);
        }
    }
};


// ---- dlp:SRVR and dlp:FKCL: Download Play, as far as a game uses it to gather its own players
//
// Some games make their local multiplayer rooms through Download Play, not through nwm::UDS themselves: the host starts a Download
// Play server, the others look for servers as "fake clients" (consoles that have the game and need no download), the host accepts
// them, "distributes" (nothing, to a fake client) and hands everyone a passphrase; then both sides end Download Play and meet again on
// a UDS network the game makes with that passphrase (one racing game: its "create a group" stood still with these services answering
// nothing, 2026-12-10). On a 3DS the Download Play module does all of it over UDS. Here it is the room engine above with three
// datagrams of its own: the room is a UDS room of game id 0x2810 whose own data is "DLP1" and the child title id; the host tells each
// console its Download Play state (and the passphrase once there is one) four times a second, and each answers with the state it
// has. Only this code's consoles understand it: no real 3DS, no child program sent to a console without the game.
// The states and the commands' words are 3dbrew's and Azahar's (src/core/hle/service/dlp).
constexpr u32 DLP_GAME = 0x2810;
constexpr u32 DLP_NO_DATA = 1007u | 43u << 10 | 4u << 21 | 25u << 27;
constexpr u32 DLP_TIMEOUT = 1022u | 43u << 10 | 9u << 21 | 25u << 27;
constexpr u32 DLP_WRONG_STATE = 1u | 43u << 10 | 5u << 21 | 28u << 27;
enum : u8 { C_NONE = 0, C_INITIALIZED = 1, C_SCANNING = 2, C_JOINED = 5, C_DOWNLOADING = 6, C_WAITING = 7, C_COMPLETE = 9, C_ASKING = 64 };
enum : u32 { S_NONE = 0, S_INITIALIZED = 1, S_ACCEPTING = 2, S_PREPARING = 6, S_DISTRIBUTING = 7, S_NEEDS_PASSPHRASE = 8, S_COMPLETE = 9 };

struct DlpSeen {
    u8 mac[6];
    u64 title;
    u8 max, total;
    Node players[MAX_NODES];
    localplay::Found found;
    u64 at;
};
struct {
    // the server's side
    u32 srv_state = S_NONE;
    bool hosting = false, manual = false;
    u8 max_clients = 0;
    u8 cl_state[MAX_NODES] = {}, cl_has[MAX_NODES] = {};  // each console's state, and the one it last said it has
    bool have_pass = false;
    u8 pass[9] = {};
    u64 step_at = 0;
    std::shared_ptr<Event> srv_event;
    // the fake client's
    u8 clt_state = C_NONE;
    bool scanning = false, in_session = false;
    u32 scan_gen = 0, iter = 0, max_seen = 16;
    u64 scan_title = 0;
    std::vector<DlpSeen> seen;
    u8 got_pass[9] = {};
    std::shared_ptr<Event> clt_event;
    u16 fallback_name[10] = {};
} dlp;

u64 dlp_child_title() { return 0x0004000100000000ull | (g_game.program_id & 0xFFFFFFFFull); }

void dlp_tell(int slot) {
    std::vector<u8> b = {dlp.cl_state[slot], (u8)dlp.have_pass};
    put(b, dlp.pass, 9);
    g_uds->send(g_uds->nodes[slot].addr, DLPSTATE, b);
}
void dlp_joined(int slot) {
    if (!dlp.hosting) return;
    dlp.cl_state[slot] = dlp.manual ? C_ASKING : C_JOINED;
    dlp.cl_has[slot] = 0;
    LOG("[dlp] node %d asks to play%s\n", slot + 1, dlp.manual ? "" : ": accepted");
    if (dlp.srv_event) dlp.srv_event->signal();
    dlp_tell(slot);
}
void dlp_left(int slot) {
    if (!dlp.hosting) return;
    dlp.cl_state[slot] = dlp.cl_has[slot] = 0;
    if (dlp.srv_event) dlp.srv_event->signal();
}
// (host, four times a second) the steps that take no one's doing, and everyone told where they stand
void dlp_tick() {
    if (!dlp.hosting) return;
    const u64 now = now_ns();
    const u32 before = dlp.srv_state;
    if (dlp.srv_state == S_PREPARING && now - dlp.step_at > 400000000ull) {
        // nothing to send to consoles that have the game: each is done as soon as it knows the distribution began
        bool all = true;
        for (int i = 1; i < MAX_NODES; i++)
            if (g_uds->nodes[i].used && dlp.cl_state[i] == C_DOWNLOADING) {
                if (dlp.cl_has[i] == C_DOWNLOADING || dlp.cl_has[i] == C_WAITING || now - dlp.step_at > 3000000000ull) dlp.cl_state[i] = C_WAITING;
                else all = false;
            }
        if (all) dlp.srv_state = S_NEEDS_PASSPHRASE, dlp.step_at = now;
    } else if (dlp.srv_state == S_NEEDS_PASSPHRASE && dlp.have_pass) {
        bool all = true;
        for (int i = 1; i < MAX_NODES; i++)
            if (g_uds->nodes[i].used && dlp.cl_state[i] == C_COMPLETE && dlp.cl_has[i] != C_COMPLETE) all = false;
        if (all || now - dlp.step_at > 3000000000ull) {
            dlp.srv_state = S_COMPLETE;
            LOG("[dlp] every console has the passphrase: Download Play's part is done\n");
        }
    }
    if (dlp.srv_state != before && dlp.srv_event) dlp.srv_event->signal();
    for (int i = 1; i < MAX_NODES; i++)
        if (g_uds->nodes[i].used && dlp.cl_state[i]) dlp_tell(i);
}
void dlp_packet(u32 from, u8 type, const u8 *b, size_t n) {
    if (type == DLPSTATE) {
        if (!dlp.in_session || g_uds->status != CLIENT || from != g_uds->host_addr || n < 11) return;
        g_uds->host_seen = now_ns();
        if (b[1]) memcpy(dlp.got_pass, b + 2, 9);
        if (b[0] && b[0] != dlp.clt_state) {
            LOG("[dlp] the host has this console at state %u (was %u)\n", b[0], dlp.clt_state);
            dlp.clt_state = b[0];
            if (dlp.clt_event) dlp.clt_event->signal();
        }
        g_uds->send(from, DLPHAVE, {dlp.clt_state});
    } else if (type == DLPHAVE) {
        const int slot = g_uds->slot_of(from);
        if (!dlp.hosting || slot <= 0 || n < 1) return;
        g_uds->nodes[slot].seen = now_ns();
        dlp.cl_has[slot] = b[0];
    }
}

// (lock held) a room of ours left, whichever side this console was
void dlp_end_room(IPC &ipc) {
    Uds &u = *g_uds;
    if (u.status == HOST) {
        for (int k = 0; k < 2; k++)
            for (int i = 1; i < MAX_NODES; i++) u.send(u.nodes[i].addr, CLOSE);
        u.reset(0);
        run_blocked(*ipc.lk, [] { localplay::unhost(); });
    } else if (u.status == CLIENT) {
        for (int k = 0; k < 2; k++) u.send(u.host_addr, LEAVE);
        u.reset(0);
        run_blocked(*ipc.lk, [] { localplay::leave(); });
    } else {
        u.settle_link(*ipc.lk);
    }
    dlp.hosting = dlp.in_session = false;
    memset(dlp.cl_state, 0, sizeof dlp.cl_state);
    memset(dlp.cl_has, 0, sizeof dlp.cl_has);
}

void dlp_node_info(IPC &ipc, const Node &nd, u32 node) {
    u8 o[40] = {};
    memcpy(o, nd.info, 8);
    memcpy(o + 12, nd.info + 8, 20);
    memcpy(o + 36, &node, 4);
    ipc.ok(11);
    for (int i = 0; i < 10; i++) {
        u32 w;
        memcpy(&w, o + 4 * i, 4);
        ipc.set(2 + i, w);
    }
}
void dlp_name(IPC &ipc, int first_word) {
    for (int i = 0; i < 10; i++) dlp.fallback_name[i] = (u16)(ipc[first_word + i / 2] >> (16 * (i & 1)));
}

// (detailed log) each command the first few times, and again whenever the state it is asked in is a new one
void dlp_trace(const char *who, IPC &ipc, u32 state) {
    static u32 times[2][0x20], last[2][0x20];
    if (rt_log_level() < LOG_DETAILED) return;
    const int w = who[0] == 'F', c = ipc.cmd() & 0x1F;
    if (times[w][c]++ >= 3 && last[w][c] == state) return;
    last[w][c] = state;
    LOG("[dlp] %s command %08x (%08x %08x %08x), state %u\n", who, ipc[0], ipc[1], ipc[2], ipc[3], state);
}

struct DlpServer : Service {
    using Service::Service;
    void handle(IPC &ipc) override {
        Uds &u = *g_uds;
        dlp_trace("SRVR", ipc, dlp.srv_state);
        // done: as on a 3DS, the server's network ends there and no console is in it any more (each goes on to the game's own room)
        if (dlp.srv_state == S_COMPLETE && dlp.hosting) dlp_end_room(ipc);
        switch (ipc.cmd()) {
        case 0x0001:    // Initialize(shared memory size, most clients, process id, 3 words; shared memory, event)
        case 0x000F: {  // InitializeWithName(the same, then the player's name)
            const bool named = ipc.cmd() == 0x000F;
            memset(dlp.fallback_name, 0, sizeof dlp.fallback_name);
            if (named) dlp_name(ipc, 7);
            dlp.srv_event = get<Event>(ipc[named ? 15 : 9]);
            dlp.max_clients = (u8)std::clamp<u32>(ipc[2] & 0xFF, 1, MAX_NODES - 1);
            if (u.status != NOT_CONNECTED) dlp_end_room(ipc);
            u.bring_up(*ipc.lk, dlp.fallback_name);
            dlp.srv_state = S_INITIALIZED;
            dlp.hosting = dlp.have_pass = false;
            LOG("[dlp] a Download Play server for up to %u other consoles\n", dlp.max_clients);
            ipc.ok();
            break;
        }
        case 0x0002:  // Finalize
            if (dlp.hosting || u.status == HOST) dlp_end_room(ipc);
            dlp.srv_state = S_NONE;
            dlp.srv_event = nullptr;
            LOG("[dlp] the Download Play server ended\n");
            ipc.ok();
            break;
        case 0x0003:  // GetServerState
            ipc.ok(2);
            ipc.set(2, dlp.srv_state);
            break;
        case 0x0004:  // GetEventDescription
            ipc.ok(7);
            for (int i = 2; i < 8; i++) ipc.set(i, 0);
            break;
        case 0x0005: {  // StartAccepting(the game accepts each console itself, channel)
            if (dlp.srv_state == S_NONE) {
                ipc.result(DLP_WRONG_STATE);
                break;
            }
            if (!dlp.hosting) {
                u8 info[NET_INFO] = {};
                info[NI_CHANNEL] = (u8)ipc[2];
                info[NI_COMM_ID + 2] = (u8)(DLP_GAME >> 8), info[NI_COMM_ID + 3] = (u8)DLP_GAME;
                info[NI_MAX] = (u8)(dlp.max_clients + 1);
                const u64 title = dlp_child_title();
                memcpy(info + NI_APP_DATA, "DLP1", 4);
                memcpy(info + NI_APP_DATA + 4, &title, 8);
                info[NI_APP_SIZE] = 12;
                dlp.manual = ipc[1] & 0xFF;
                memset(dlp.cl_state, 0, sizeof dlp.cl_state);
                dlp.hosting = true;  // (before the room exists: a console may join while the link makes it)
                if (const u32 r = u.begin_hosting(ipc, info, sizeof info)) {
                    dlp.hosting = false;
                    ipc.result(r);
                    break;
                }
            } else {
                u.net[NI_ATTRIBUTES + 1] &= (u8)~2;
                u.advertise();
            }
            dlp.srv_state = S_ACCEPTING;
            ipc.ok();
            break;
        }
        case 0x0006:  // EndAccepting: no more consoles in; those in stay
            if (dlp.hosting) {
                u.net[NI_ATTRIBUTES + 1] |= 2;
                u.advertise();
            }
            if (dlp.srv_state == S_ACCEPTING) dlp.srv_state = S_INITIALIZED;
            ipc.ok();
            break;
        case 0x0007:  // StartDistribution
            for (int i = 1; i < MAX_NODES; i++)
                if (u.nodes[i].used && dlp.cl_state[i]) dlp.cl_state[i] = C_DOWNLOADING;
            if (dlp.hosting) {
                u.net[NI_ATTRIBUTES + 1] |= 2;
                u.advertise();
            }
            dlp.srv_state = S_PREPARING, dlp.step_at = now_ns();
            LOG("[dlp] distribution started (%d other consoles)\n", u.total() - 1);
            dlp_tick();
            ipc.ok();
            break;
        case 0x0008: {  // SendWirelessRebootPassphrase(9 bytes)
            for (int i = 0; i < 9; i++) dlp.pass[i] = (u8)(ipc[1 + i / 4] >> (8 * (i & 3)));
            dlp.have_pass = true;
            for (int i = 1; i < MAX_NODES; i++)
                if (u.nodes[i].used && dlp.cl_state[i]) dlp.cl_state[i] = C_COMPLETE;
            if (dlp.srv_state != S_COMPLETE) dlp.srv_state = S_NEEDS_PASSPHRASE, dlp.step_at = now_ns();
            for (int k = 0; k < 2; k++) dlp_tick();
            ipc.ok();
            break;
        }
        case 0x0009: {  // AcceptClient(node)
            const u32 node = ipc[1] & 0xFFFF;
            if (node < 2 || node > MAX_NODES || !u.nodes[node - 1].used) {
                ipc.result(DLP_NO_DATA);
                break;
            }
            if (dlp.cl_state[node - 1] == C_ASKING) {
                dlp.cl_state[node - 1] = C_JOINED;
                LOG("[dlp] node %u accepted\n", node);
                dlp_tell(node - 1);
            }
            ipc.ok();
            break;
        }
        case 0x000A: {  // DisconnectClient(node)
            const u32 node = ipc[1] & 0xFFFF;
            if (node < 2 || node > MAX_NODES || !u.nodes[node - 1].used) {
                ipc.result(DLP_NO_DATA);
                break;
            }
            for (int k = 0; k < 2; k++) u.send(u.nodes[node - 1].addr, CLOSE);
            u.remove_node(node - 1, "the game put it out");
            ipc.ok();
            break;
        }
        case 0x000B: {  // GetConnectingClients(room for how many, mapped buffer): the node numbers of the consoles in
            const u32 room = ipc[1], desc = ipc[2], buf = ipc[3];
            u32 count = 0;
            for (int i = 1; i < MAX_NODES; i++) {
                if (!dlp.hosting || !u.nodes[i].used || !dlp.cl_state[i]) continue;
                if (count < room) w16(buf + 2 * count, (u16)(i + 1));
                count++;
            }
            ipc.ok(2, 2);
            ipc.set(2, count);
            ipc.set(3, desc);
            ipc.set(4, buf);
            break;
        }
        case 0x000C: {  // GetClientInfo(node)
            const u32 node = ipc[1] & 0xFFFF;
            if (node < 2 || node > MAX_NODES || !u.nodes[node - 1].used) ipc.result(DLP_NO_DATA);
            else dlp_node_info(ipc, u.nodes[node - 1], node);
            break;
        }
        case 0x000D: {  // GetClientState(node): its state, whether it is in, its number; units to download and downloaded
            const u32 node = ipc[1] & 0xFFFF;
            if (node < 2 || node > MAX_NODES || !u.nodes[node - 1].used || !dlp.cl_state[node - 1]) {
                ipc.result(DLP_NO_DATA);
                break;
            }
            const u8 s = dlp.cl_state[node - 1];
            ipc.ok(6);
            ipc.set(2, (u32)s << 24 | (u32)(s != C_ASKING) << 16 | node);
            for (int i = 3; i < 7; i++) ipc.set(i, 0);
            break;
        }
        case 0x000E:  // IsChild(process id): no (see the small service in misc.cpp)
        case 0x0010:  // GetDupNoticeNeed
            ipc.ok(2);
            ipc.set(2, 0);
            break;
        default:
            unimplemented(ipc);
        }
    }
};

struct DlpFakeClient : Service {
    using Service::Service;

    static int find(const u8 *mac) {
        for (size_t i = 0; i < dlp.seen.size(); i++)
            if (!memcmp(dlp.seen[i].mac, mac, 6)) return (int)i;
        return -1;
    }
    static void mac_of(IPC &ipc, int word, u8 *mac) {
        const u32 a = ipc[word], b = ipc[word + 1];
        memcpy(mac, &a, 4);
        memcpy(mac + 4, &b, 2);
    }
    // (lock held, every half second while scanning) the servers around
    static void scan(u32 gen) {
        if (gen != dlp.scan_gen || !dlp.scanning) return;
        Uds &u = *g_uds;
        const u64 now = now_ns();
        bool changed = false;
        if (u.status == NOT_CONNECTED && u.link_up && !u.link_stale) {
            std::vector<localplay::Found> found(16);
            found.resize(localplay::scan(DLP_GAME, found.data(), found.size()));
            for (const auto &f : found) {
                u8 n[NET_INFO];
                DlpSeen s{};
                if (!read_advert(f, n, s.players) || be32(n + NI_COMM_ID) != DLP_GAME || n[NI_APP_SIZE] < 12 || memcmp(n + NI_APP_DATA, "DLP1", 4)) continue;
                memcpy(&s.title, n + NI_APP_DATA + 4, 8);
                if (dlp.scan_title && s.title != dlp.scan_title) continue;
                memcpy(s.mac, n + NI_MAC, 6);
                s.max = n[NI_MAX], s.total = n[NI_TOTAL];
                s.found = f, s.at = now;
                const int at = find(s.mac);
                if (at >= 0) {
                    changed |= dlp.seen[at].total != s.total;
                    dlp.seen[at] = s;
                } else if (dlp.seen.size() < dlp.max_seen) {
                    LOG("[dlp] a Download Play server found (%u of %u in it)\n", s.total, s.max);
                    dlp.seen.push_back(s);
                    changed = true;
                }
            }
            for (size_t i = 0; i < dlp.seen.size();)
                if (now - dlp.seen[i].at > 6000000000ull) {
                    LOG("[dlp] a Download Play server is gone\n");
                    dlp.seen.erase(dlp.seen.begin() + i);
                    changed = true;
                } else {
                    i++;
                }
        }
        if (changed && dlp.clt_event) dlp.clt_event->signal();
        add_timeout(now + 500000000ull, [gen] { scan(gen); });
    }
    static void out(IPC &ipc, const std::vector<u8> &b) {
        u32 room = 0;
        const u32 dst = ipc.static_buffer(0, &room);
        const u32 n = std::min<u32>(room, (u32)b.size());
        memcpy(gptr(dst), b.data(), n);
        ipc.ok(1, 2);
        ipc.static_desc(2, 0, n);
    }
    static void title_info(IPC &ipc, const DlpSeen &s) {
        std::vector<u8> b(5032);
        const u32 unique = (u32)(s.title & 0xFFFFFFFFu) >> 8, variation = (u32)(s.title & 0xFF);
        memcpy(b.data(), &unique, 4);
        memcpy(b.data() + 4, &variation, 4);
        memcpy(b.data() + 8, s.mac, 6);
        out(ipc, b);
    }

    void handle(IPC &ipc) override {
        Uds &u = *g_uds;
        dlp_trace("FKCL", ipc, dlp.clt_state);
        switch (ipc.cmd()) {
        case 0x0001:    // Initialize(shared memory size, most servers kept; shared memory, event)
        case 0x0011: {  // InitializeWithName(the same, then the player's name)
            const bool named = ipc.cmd() == 0x0011;
            memset(dlp.fallback_name, 0, sizeof dlp.fallback_name);
            if (named) dlp_name(ipc, 3);
            dlp.clt_event = get<Event>(ipc[named ? 11 : 5]);
            dlp.max_seen = std::clamp<u32>(ipc[2], 1, 16);
            if (u.status != NOT_CONNECTED) dlp_end_room(ipc);
            u.bring_up(*ipc.lk, dlp.fallback_name);
            dlp.clt_state = C_INITIALIZED;
            dlp.scanning = dlp.in_session = false;
            dlp.seen.clear();
            ipc.ok();
            break;
        }
        case 0x0002:  // Finalize
            dlp.scanning = false, dlp.scan_gen++;
            if (dlp.in_session) dlp_end_room(ipc);
            dlp.clt_state = C_NONE;
            dlp.clt_event = nullptr;
            ipc.ok();
            break;
        case 0x0003:  // GetEventDescription
            ipc.ok(7);
            for (int i = 2; i < 8; i++) ipc.set(i, 0);
            break;
        case 0x0004:  // GetChannels: a handle for StartScan
            ipc.ok(2);
            ipc.set(2, 0x0421);
            break;
        case 0x0005: {  // StartScan(that handle, child title id or 0, a server's address or 0, ?)
            if (dlp.clt_state != C_INITIALIZED && dlp.clt_state != C_SCANNING) {
                ipc.result(DLP_WRONG_STATE);
                break;
            }
            dlp.scan_title = (u64)ipc[2] | (u64)ipc[3] << 32;
            dlp.seen.clear();
            dlp.iter = 0;
            dlp.clt_state = C_SCANNING;
            dlp.scanning = true;
            const u32 gen = ++dlp.scan_gen;
            LOG("[dlp] looking for Download Play servers (title %016llx)\n", (unsigned long long)dlp.scan_title);
            add_timeout(now_ns() + 1000000, [gen] { scan(gen); });
            ipc.ok();
            break;
        }
        case 0x0006:  // StopScan
            dlp.scanning = false, dlp.scan_gen++;
            if (dlp.clt_state == C_SCANNING) dlp.clt_state = C_INITIALIZED;
            ipc.ok();
            break;
        case 0x0007: {  // GetServerInfo(address): who hosts it and how full it is
            u8 mac[6];
            mac_of(ipc, 1, mac);
            const int at = find(mac);
            if (at < 0) {
                ipc.result(DLP_NO_DATA);
                break;
            }
            const DlpSeen &s = dlp.seen[at];
            std::vector<u8> b(0x298);
            memcpy(b.data(), s.mac, 6);
            b[7] = 3;  // the signal: strong
            b[8] = s.max, b[9] = s.total;
            for (int i = 0; i < MAX_NODES; i++) {
                if (!s.players[i].used) continue;
                u8 *o = b.data() + 0x10 + 0x28 * i;
                const u32 node = i + 1;
                memcpy(o, s.players[i].info, 8);
                memcpy(o + 12, s.players[i].info + 8, 20);
                memcpy(o + 36, &node, 4);
            }
            b[0x294] = 6;
            out(ipc, b);
            break;
        }
        case 0x0008: {  // GetTitleInfo(address, child title id)
            u8 mac[6];
            mac_of(ipc, 1, mac);
            const int at = find(mac);
            if (at < 0) ipc.result(DLP_NO_DATA);
            else title_info(ipc, dlp.seen[at]);
            break;
        }
        case 0x0009:  // GetTitleInfoInOrder(1: from the first again): the next server found
            if ((ipc[1] & 0xFF) == 1) dlp.iter = 0;
            if (dlp.iter >= dlp.seen.size()) ipc.result(DLP_NO_DATA);
            else title_info(ipc, dlp.seen[dlp.iter++]);
            break;
        case 0x000A: {  // DeleteScanInfo(address)
            u8 mac[6];
            mac_of(ipc, 1, mac);
            const int at = find(mac);
            if (at < 0) {
                ipc.result(DLP_NO_DATA);
                break;
            }
            dlp.seen.erase(dlp.seen.begin() + at);
            ipc.ok();
            break;
        }
        case 0x000B: {  // StartFakeSession(address, child title id): into that server's room; back once in, or not
            u8 mac[6];
            mac_of(ipc, 1, mac);
            const int at = find(mac);
            if (at < 0) {
                ipc.result(DLP_NO_DATA);
                break;
            }
            // already in a server's room: an error, as on a 3DS. One game asks five times in a row; answered each time by leaving
            // and joining again, the host saw this console come and go five times (2026-12-10).
            if (dlp.in_session && u.status == CLIENT) {
                ipc.result(DLP_WRONG_STATE);
                break;
            }
            if (u.status != NOT_CONNECTED) dlp_end_room(ipc);
            dlp.scanning = false, dlp.scan_gen++;
            u.rooms = {dlp.seen[at].found};
            u8 info[0x3C] = {};
            memcpy(info + NI_MAC, mac, 6);
            dlp.in_session = true;
            dlp.clt_state = C_ASKING;
            memset(dlp.got_pass, 0, 9);
            if (u.connect(ipc, info, sizeof info, 1)) {
                dlp.in_session = false;
                dlp.clt_state = C_INITIALIZED;
                LOG("[dlp] that Download Play server couldn't be joined\n");
                ipc.result(DLP_TIMEOUT);
                break;
            }
            LOG("[dlp] in a Download Play server's room, as node %u\n", u.my_node);
            ipc.ok();
            break;
        }
        case 0x000C: {  // GetMyStatus: the state, whether in a server's room, the node number; units to download and downloaded
            const bool in = dlp.in_session && u.status == CLIENT;
            if (dlp.in_session && !in && dlp.clt_state != C_COMPLETE) dlp.in_session = false, dlp.clt_state = C_INITIALIZED;  // (the room is gone)
            const u8 s = dlp.clt_state == C_ASKING ? (u8)C_JOINED : dlp.clt_state;
            ipc.ok(6);
            ipc.set(2, (u32)s << 24 | (u32)in << 16 | (in ? u.my_node : 0));
            for (int i = 3; i < 7; i++) ipc.set(i, 0);
            break;
        }
        case 0x000D: {  // GetConnectingNodes(room for how many): the node numbers in the room
            const u32 room = ipc[1] & 0xFFFF;
            std::vector<u8> b(2 * room);
            u32 count = 0;
            for (int i = 0; i < MAX_NODES; i++) {
                if (!dlp.in_session || u.status != CLIENT || !u.nodes[i].used) continue;
                if (count < room) b[2 * count] = (u8)(i + 1);
                count++;
            }
            u32 space = 0;
            const u32 dst = ipc.static_buffer(0, &space);
            const u32 n = std::min<u32>(space, (u32)b.size());
            memcpy(gptr(dst), b.data(), n);
            ipc.ok(2, 2);
            ipc.set(2, count);
            ipc.static_desc(3, 0, n);
            break;
        }
        case 0x000E: {  // GetNodeInfo(node)
            const u32 node = ipc[1] & 0xFFFF;
            if (!node || node > MAX_NODES || !u.nodes[node - 1].used) ipc.result(DLP_NO_DATA);
            else dlp_node_info(ipc, u.nodes[node - 1], node);
            break;
        }
        case 0x000F:  // GetWirelessRebootPassphrase
            ipc.ok(4);
            for (int i = 0; i < 3; i++) {
                u32 w = 0;
                memcpy(&w, dlp.got_pass + 4 * i, i < 2 ? 4 : 1);
                ipc.set(2 + i, w);
            }
            break;
        case 0x0010:  // StopSession
            if (dlp.in_session || u.status == CLIENT) dlp_end_room(ipc);
            if (dlp.clt_state != C_NONE) dlp.clt_state = C_INITIALIZED;
            ipc.ok();
            break;
        default:
            unimplemented(ipc);
        }
    }
};

}  // namespace

std::shared_ptr<Service> make_uds_link() {
    if (!localplay::available()) return nullptr;
    auto s = std::make_shared<Uds>("nwm::UDS");
    g_uds = s.get();
    return s;
}

// Download Play's two services over that link (after make_uds_link). False with no link: misc.cpp's small ones stay.
bool register_dlp_link() {
    if (!g_uds) return false;
    register_service(std::make_shared<DlpServer>("dlp:SRVR"));
    register_service(std::make_shared<DlpFakeClient>("dlp:FKCL"));
    return true;
}

}  // namespace kernel
