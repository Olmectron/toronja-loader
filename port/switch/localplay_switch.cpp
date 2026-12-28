// The Switch's link to other consoles for the 3DS's local wireless play (runtime/localplay.h, services/uds.cpp), two ways:
//
//   WIRELESS  the console's own local wireless (LDN), as its games use it: the host makes a network, the others scan for it and connect,
//             and the game's datagrams go over UDP on it. No router. The network belongs to the title this runs as: two consoles find
//             each other only when both run the same title (the game's own NSP on both, or the same game taken over on both).
//   NETWORK   consoles on the same Wi-Fi or wired network: the host says so by UDP broadcast four times a second, the others hear it.
//             Any mix of consoles, whatever title each runs as.
//
// Both carry the same datagrams (uds.cpp's), so the choice only decides who can find whom.
#include <switch.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "localplay.h"
#include "rt.h"

bool switch_sockets();  // share_switch.cpp: the sockets, made once for whoever asks first

namespace localplay {
enum { OFF = 0, WIRELESS = 1, NETWORK = 2 };
void set_mode(int mode);  // the frontend, before the game starts: the game's own option

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
constexpr u16 PORT = 28310;
constexpr u8 PASSPHRASE[16] = {0x33, 0x64, 0x73, 0x2d, 0x6e, 0x78, 0x20, 0x6c, 0x6f, 0x63, 0x61, 0x6c, 0x70, 0x6c, 0x61, 0x79};
constexpr u8 BEACON[4] = {'U', 'D', 'S', 'B'};  // NETWORK: a host's broadcast, then its key and its advert
constexpr auto HEARD_FOR = milliseconds(3000), LOOK_FOR = milliseconds(4000);

std::atomic<int> g_mode{WIRELESS};
Receiver g_receiver;
bool g_started;

// the socket and its thread
std::atomic<int> g_sock{-1};
std::thread g_rx;
std::atomic<bool> g_rx_quit{false};

// the rooms heard of
struct Heard {
    Found room;
    u32 key;
    Clock::time_point at;
};
std::mutex g_heard_mutex;
std::vector<Heard> g_heard;
// WIRELESS: the networks scans found, each under a token made from its access point's address (g_radio held). Kept a while after a scan
// that missed one: a scan doesn't hear every network every time, and the room the player picks must still be here to connect to
// (2026-12-09: a first try to join failed at once because the scan after the one that showed the room had come back empty).
struct Network {
    u32 token;
    LdnNetworkInfo info;
    Clock::time_point at;
};
std::vector<Network> g_networks;

// the worker: looks for rooms while the game asks (WIRELESS), says a hosted room is there (NETWORK)
std::thread g_worker;
std::atomic<bool> g_worker_quit{false};
std::atomic<long long> g_look_until{0};  // steady clock ms
std::atomic<u32> g_look_key{0};
std::mutex g_radio;  // the local wireless's state: one of the calls below, or the worker's scan, at a time
enum { IDLE, STATION, HOSTING, JOINED } g_radio_state = IDLE;
std::atomic<bool> g_ldn;

std::mutex g_host_mutex;
bool g_hosting;
u32 g_host_key;
std::vector<u8> g_advert;

long long now_ms() { return std::chrono::duration_cast<milliseconds>(Clock::now().time_since_epoch()).count(); }

// what the frontend tells the player (began)
std::atomic<int> g_began{0};
std::atomic<long long> g_used{-1000000};
std::atomic<bool> g_refused{false};
void used() {
    const long long t = now_ms();
    if (t - g_used.exchange(t) > 30000) g_refused = false, g_began++;
}
void refused(bool is) {  // (told when it changes: also that it works after all, with flight mode turned off meanwhile)
    if (g_refused.exchange(is) != is) g_began++;
}
void not_even_started() {
    const long long t = now_ms();
    const bool again = t - g_used.exchange(t) > 30000;
    if (!g_refused.exchange(true) || again) g_began++;
}
u16 scene_of(u32 key) { return (u16)(key ^ key >> 16) | 0x8000; }

void heard(const Found &room, u32 key) {
    std::lock_guard<std::mutex> lk(g_heard_mutex);
    for (auto &h : g_heard) {
        if (h.key != key || h.room.addr != room.addr || h.room.token != room.token) continue;
        h.room = room, h.at = Clock::now();
        return;
    }
    g_heard.push_back({room, key, Clock::now()});
}

void rx_loop() {
    std::vector<u8> buf(PACKET_MAX);
    while (!g_rx_quit) {
        const int s = g_sock;
        pollfd p{s, POLLIN, 0};
        if (s < 0 || poll(&p, 1, 100) <= 0) continue;
        // (all that waits, each time. One at a time, what came was seen to stay more than a second behind)
        for (int k = 0; k < 64; k++) {
            sockaddr_in from{};
            socklen_t fl = sizeof from;
            const ssize_t n = recvfrom(s, buf.data(), buf.size(), MSG_DONTWAIT, (sockaddr *)&from, &fl);
            if (n < 0) break;
            if (n < 5) continue;
            const u32 addr = ntohl(from.sin_addr.s_addr);
            if (!memcmp(buf.data(), BEACON, 4)) {
                if (n < 8 || (size_t)n - 8 > ADVERT_MAX || g_mode != NETWORK || addr == ntohl(gethostid())) continue;
                Found f{};
                u32 key;
                memcpy(&key, buf.data() + 4, 4);
                f.addr = addr;
                f.advert_size = (u16)(n - 8);
                memcpy(f.advert, buf.data() + 8, n - 8);
                heard(f, key);
                continue;
            }
            if (g_receiver) g_receiver(addr, buf.data(), (size_t)n);
        }
    }
}

bool open_socket() {
    if (g_sock >= 0) return true;
    if (!switch_sockets()) return false;
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        LOG("[localplay] no socket (%d)\n", errno);
        return false;
    }
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    int big = 256 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(PORT);
    if (bind(s, (sockaddr *)&a, sizeof a) < 0) {
        LOG("[localplay] the socket couldn't take port %u (%d)\n", PORT, errno);
        close(s);
        return false;
    }
    g_rx_quit = false;
    g_sock = s;
    g_rx = std::thread(rx_loop);
    return true;
}

void close_socket() {
    if (g_sock < 0) return;
    g_rx_quit = true;
    if (g_rx.joinable()) g_rx.join();
    close(g_sock.exchange(-1));
}

void send_raw(u32 to, const u8 *data, size_t size) {
    const int s = g_sock;
    if (s < 0) return;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(to);
    a.sin_port = htons(PORT);
    sendto(s, data, size, 0, (sockaddr *)&a, sizeof a);
}

LdnSecurityConfig security() {
    LdnSecurityConfig c{};
    c.security_mode = LdnSecurityMode_Product;
    c.passphrase_size = sizeof PASSPHRASE;
    memcpy(c.passphrase, PASSPHRASE, sizeof PASSPHRASE);
    return c;
}
LdnUserConfig user() {
    LdnUserConfig u{};
    strncpy(u.user_name, "3ds-nx", sizeof u.user_name - 1);
    return u;
}

// (g_radio held) the local wireless back to doing nothing, whatever it was doing
void radio_idle() {
    if (!g_ldn) return;
    if (g_radio_state == HOSTING) ldnDestroyNetwork(), ldnCloseAccessPoint();
    if (g_radio_state == JOINED) ldnDisconnect();
    if (g_radio_state == JOINED || g_radio_state == STATION) ldnCloseStation();
    g_radio_state = IDLE;
}

// (g_radio held) one look around for rooms of this key. False: it couldn't be
bool radio_scan(u32 key) {
    if (g_radio_state == IDLE) {
        const Result rc = ldnOpenStation();
        if (R_FAILED(rc)) {
            static Result told;
            if (rc != told) LOG("[localplay] local wireless can't look for rooms (ldnOpenStation %x)\n", rc), told = rc;
            refused(true);
            return false;
        }
        g_radio_state = STATION, refused(false);
    }
    if (g_radio_state != STATION && g_radio_state != HOSTING) return false;
    LdnScanFilter filter{};
    filter.network_id.intent_id.local_communication_id = -1;  // (the title this runs as)
    filter.network_id.intent_id.scene_id = scene_of(key);
    filter.flags = LdnScanFilterFlag_IntentId;
    std::vector<LdnNetworkInfo> list(8);
    s32 n = 0;
    const long long from = now_ms();
    const Result rc = ldnScan(0, &filter, list.data(), (s32)list.size(), &n);
    static bool timed[2];
    if (bool &told = timed[g_radio_state == HOSTING]; !told) told = true, LOG("[localplay] a look around%s takes %lld ms (%x)\n", g_radio_state == HOSTING ? " with a room open" : "", now_ms() - from, rc);
    if (R_FAILED(rc)) {
        static Result told;
        if (rc != told) LOG("[localplay] ldnScan: %x\n", rc), told = rc;
        return false;
    }
    list.resize(std::clamp<s32>(n, 0, 8));
    const auto now = Clock::now();
    for (const LdnNetworkInfo &net : list) {
        Found f{};
        const u8 *b = net.common.bssid.addr;
        f.token = ((u32)b[2] << 24 | (u32)b[3] << 16 | (u32)b[4] << 8 | b[5]) ^ ((u32)b[0] << 8 | b[1]);
        f.advert_size = std::min<u16>(net.advertise_data_size, ADVERT_MAX);
        memcpy(f.advert, net.advertise_data, f.advert_size);
        auto it = std::find_if(g_networks.begin(), g_networks.end(), [&](const Network &k) { return k.token == f.token; });
        if (it == g_networks.end()) g_networks.push_back({f.token, net, now});
        else it->info = net, it->at = now;
        heard(f, key);
    }
    g_networks.erase(std::remove_if(g_networks.begin(), g_networks.end(), [&](const Network &k) { return now - k.at > HEARD_FOR * 4; }), g_networks.end());
    return true;
}

void worker_loop() {
    auto beacon_at = Clock::now(), scan_at = beacon_at;
    while (!g_worker_quit) {
        if (g_mode == WIRELESS) {
            std::unique_lock<std::mutex> lk(g_radio);
            const bool looking = now_ms() < g_look_until;
            if (looking && (g_radio_state == IDLE || g_radio_state == STATION)) {
                if (radio_scan(g_look_key)) continue;  // (a scan takes its time: straight on to the next)
                lk.unlock();
                std::this_thread::sleep_for(milliseconds(450));  // (refused at once: flight mode)
                continue;
            }
            // with a room of its own, for who asks even then: now and then, for others don't hear the room while its radio is elsewhere, and
            // not at a fixed time, or two that do the same could miss each other for long
            if (!looking || g_radio_state != HOSTING) scan_at = Clock::now() + milliseconds(700 + randomGet64() % 800);
            else if (Clock::now() >= scan_at) radio_scan(g_look_key), scan_at = Clock::now() + milliseconds(1500 + randomGet64() % 1500);
            if (!looking && g_radio_state == STATION) {
                radio_idle();  // (nobody is looking any more: the console's Wi-Fi back to what it was doing)
                std::lock_guard<std::mutex> hl(g_heard_mutex);
                g_heard.clear();
            }
        } else if (Clock::now() >= beacon_at) {
            beacon_at = Clock::now() + milliseconds(250);
            std::vector<u8> b;
            {
                std::lock_guard<std::mutex> lk(g_host_mutex);
                if (g_hosting) {
                    b.assign(BEACON, BEACON + 4);
                    b.insert(b.end(), (const u8 *)&g_host_key, (const u8 *)&g_host_key + 4);
                    b.insert(b.end(), g_advert.begin(), g_advert.end());
                }
            }
            if (!b.empty()) {
                send_raw(0xFFFFFFFFu, b.data(), b.size());
                const u32 own = ntohl(gethostid());
                if (own) send_raw(own | 0xFF, b.data(), b.size());  // (a /24's own broadcast address, for routers that drop the other)
            }
        }
        std::this_thread::sleep_for(milliseconds(50));
    }
}

}  // namespace

void set_mode(int mode) { g_mode = mode >= OFF && mode <= NETWORK ? mode : OFF; }

bool available() { return g_mode != OFF; }

bool start(Receiver receiver) {
    if (g_started) return true;
    g_receiver = receiver;
    if (g_mode == WIRELESS) {
        Result rc = ldnInitialize(LdnServiceType_User);
        if (R_FAILED(rc)) {
            LOG("[localplay] no local wireless (ldnInitialize %x)\n", rc);
            not_even_started();
            return false;
        }
        g_ldn = true;
        // Left in another state by a run that didn't finish (a crash), or by screen sharing: back to the start
        if (LdnState st; R_SUCCEEDED(ldnGetState(&st)) && st != LdnState_Initialized) {
            LOG("[localplay] local wireless was in state %d: closing that first\n", (int)st);
            ldnDestroyNetwork();
            ldnCloseAccessPoint();
            ldnDisconnect();
            ldnCloseStation();
        }
        rc = ldnSetProtocol(LdnProtocol_Unknown3);  // (a Switch 1 and a Switch 2 together need it; refused elsewhere, harmlessly)
        g_radio_state = IDLE;
        LOG("[localplay] local wireless ready (%s)\n", appletGetAppletType() == AppletType_Application ? "as a title of its own" : "as an applet: only consoles also running as an applet will be found");
    } else {
        if (!open_socket()) return false;
        const u32 own = ntohl(gethostid());
        LOG("[localplay] playing with consoles on this network, from %u.%u.%u.%u port %u\n", own >> 24, own >> 16 & 255, own >> 8 & 255, own & 255, PORT);
    }
    g_worker_quit = false;
    g_worker = std::thread(worker_loop);
    g_started = true;
    return true;
}

void stop() {
    if (!g_started) return;
    g_worker_quit = true;
    if (g_worker.joinable()) g_worker.join();
    close_socket();
    {
        std::lock_guard<std::mutex> lk(g_host_mutex);
        g_hosting = false;
    }
    if (g_ldn) {
        std::lock_guard<std::mutex> lk(g_radio);
        radio_idle();
        ldnExit();
        g_ldn = false;
    }
    {
        std::lock_guard<std::mutex> lk(g_heard_mutex);
        g_heard.clear();
    }
    g_started = false;
}

// A seed and a MAC of this console's own, made once and kept on the card; the name of the console's first user
void identity(uint64_t *seed, uint16_t name[10], uint8_t mac[6]) {
    static const uint8_t k_mac[6] = {0x40, 0xF4, 0x07, 0x12, 0x34, 0x56};  // (what every game saw before there was local play)
    memset(name, 0, 20);
    *seed = 0;
    memcpy(mac, k_mac, 6);
    if (g_mode == OFF) return;
    static u64 id;
    static u16 nick[10];
    static bool made;
    if (!made) {
        made = true;
        const char *path = CARD "/3ds-nx/localplay_id.bin";
        if (FILE *f = fopen(path, "rb")) {
            if (fread(&id, 1, 8, f) != 8) id = 0;
            fclose(f);
        }
        if (!id) {
            randomGet(&id, sizeof id);
            id |= 1;
            if (FILE *f = fopen(path, "wb")) {
                fwrite(&id, 1, 8, f);
                fclose(f);
            }
        }
        // the name the console's first user has, as far as it fits a 3DS's ten characters
        Result rc = accountInitialize(AccountServiceType_Application);
        if (R_FAILED(rc)) rc = accountInitialize(AccountServiceType_System);
        if (R_SUCCEEDED(rc)) {
            AccountUid uids[ACC_USER_LIST_SIZE];
            s32 count = 0;
            AccountProfile profile;
            AccountProfileBase base{};
            if (R_SUCCEEDED(accountListAllUsers(uids, ACC_USER_LIST_SIZE, &count)) && count > 0 && R_SUCCEEDED(accountGetProfile(&profile, uids[0]))) {
                if (R_SUCCEEDED(accountProfileGet(&profile, nullptr, &base))) {
                    int n = 0;
                    for (const u8 *p = (const u8 *)base.nickname; *p && n < 10;) {  // UTF-8 to UTF-16, the 16-bit characters only
                        u32 c = *p++;
                        if (c >= 0xF0) { c = '?'; while ((*p & 0xC0) == 0x80) p++; }
                        else if (c >= 0xE0) { c &= 0x0F; for (int k = 0; k < 2 && (*p & 0xC0) == 0x80; k++) c = c << 6 | (*p++ & 0x3F); }
                        else if (c >= 0xC0) { c &= 0x1F; if ((*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F); }
                        nick[n++] = (u16)c;
                    }
                }
                accountProfileClose(&profile);
            }
            accountExit();
        }
    }
    *seed = id;
    memcpy(name, nick, 20);
    mac[0] = 0x40, mac[1] = 0xF4, mac[2] = 0x07;  // (Nintendo's, as a 3DS's is)
    mac[3] = (u8)(id >> 8), mac[4] = (u8)(id >> 24), mac[5] = (u8)(id >> 40);
}

int began() { return g_began; }
const char *began_words() { return g_mode == NETWORK ? BY_NETWORK : g_refused ? NO_WIRELESS : BY_WIRELESS; }

bool host(uint32_t key, int max_nodes, const uint8_t *advert, size_t size) {
    if (!g_started) return false;
    used();
    {
        std::lock_guard<std::mutex> lk(g_host_mutex);
        g_host_key = key;
        g_advert.assign(advert, advert + std::min(size, ADVERT_MAX));
    }
    if (g_mode == WIRELESS) {
        g_look_until = 0;
        std::lock_guard<std::mutex> lk(g_radio);
        radio_idle();
        Result rc = ldnOpenAccessPoint();
        if (R_FAILED(rc)) {
            LOG("[localplay] no room: ldnOpenAccessPoint %x (is the console's wireless on, and flight mode off?)\n", rc);
            refused(true);
            return false;
        }
        refused(false);
        const LdnSecurityConfig sec = security();
        const LdnUserConfig usr = user();
        LdnNetworkConfig net{};
        net.intent_id.local_communication_id = -1;  // the title this runs as
        net.intent_id.scene_id = scene_of(key);
        net.channel = 0;
        net.node_count_max = (s8)std::clamp(max_nodes, 2, 8);  // (the Switch's local wireless takes eight)
        net.local_communication_version = 0;
        rc = ldnCreateNetwork(&sec, &usr, &net);
        if (R_FAILED(rc)) {
            LOG("[localplay] no room: ldnCreateNetwork %x\n", rc);
            ldnCloseAccessPoint();
            return false;
        }
        g_radio_state = HOSTING;
        rc = ldnSetAdvertiseData(g_advert.data(), g_advert.size());
        LdnIpv4Address address{};
        LdnSubnetMask mask{};
        const Result rc2 = ldnGetIpv4Address(&address, &mask);
        LdnNetworkInfo info{};
        ldnGetNetworkInfo(&info);
        LOG("[localplay] local wireless room made on channel %d, address %08x (advert %x, address %x)\n", info.common.channel, address.addr, rc, rc2);
        if (!open_socket()) {
            radio_idle();
            return false;
        }
    }
    std::lock_guard<std::mutex> lk(g_host_mutex);
    g_hosting = true;
    return true;
}

void set_advert(const uint8_t *advert, size_t size) {
    std::lock_guard<std::mutex> lk(g_host_mutex);
    g_advert.assign(advert, advert + std::min(size, ADVERT_MAX));
    if (g_mode == WIRELESS && g_hosting) ldnSetAdvertiseData(g_advert.data(), g_advert.size());
}

void unhost() {
    {
        std::lock_guard<std::mutex> lk(g_host_mutex);
        g_hosting = false;
    }
    if (g_mode != WIRELESS) return;
    close_socket();
    std::lock_guard<std::mutex> lk(g_radio);
    radio_idle();
}

size_t scan(uint32_t key, Found *out, size_t max) {
    used();
    g_look_key = key;
    g_look_until = now_ms() + LOOK_FOR.count();
    std::lock_guard<std::mutex> lk(g_heard_mutex);
    const auto now = Clock::now();
    g_heard.erase(std::remove_if(g_heard.begin(), g_heard.end(), [&](const Heard &h) { return now - h.at > HEARD_FOR * (g_mode == WIRELESS ? 3 : 1); }), g_heard.end());
    size_t n = 0;
    for (const auto &h : g_heard)
        if (h.key == key && n < max) out[n++] = h.room;
    return n;
}

bool join(const Found &room, uint32_t *host_addr) {
    if (!g_started) return false;
    if (g_mode != WIRELESS) {
        *host_addr = room.addr;
        return room.addr != 0;
    }
    g_look_until = 0;
    std::lock_guard<std::mutex> lk(g_radio);
    const auto known = std::find_if(g_networks.begin(), g_networks.end(), [&](const Network &k) { return k.token == room.token; });
    if (known == g_networks.end()) {
        LOG("[localplay] that room's network isn't among the ones scans found any more\n");
        return false;
    }
    const LdnNetworkInfo target = known->info;
    if (g_radio_state != STATION) {
        radio_idle();
        if (const Result rc = ldnOpenStation(); R_FAILED(rc)) {
            LOG("[localplay] ldnOpenStation: %x\n", rc);
            return false;
        }
        g_radio_state = STATION;
    }
    const LdnSecurityConfig sec = security();
    const LdnUserConfig usr = user();
    Result rc = 0;
    for (int i = 0; i < 3; i++) {
        rc = ldnConnect(&sec, &usr, 0, 0, &target);
        if (R_SUCCEEDED(rc)) break;
        std::this_thread::sleep_for(milliseconds(200));
    }
    if (R_FAILED(rc)) {
        LOG("[localplay] couldn't get on the room's network (ldnConnect %x)\n", rc);
        return false;
    }
    g_radio_state = JOINED;
    LdnNetworkInfo info{};
    LdnIpv4Address address{};
    LdnSubnetMask mask{};
    rc = ldnGetNetworkInfo(&info);
    ldnGetIpv4Address(&address, &mask);
    if (R_FAILED(rc) || !info.nodes[0].ip_addr.addr || !open_socket()) {
        LOG("[localplay] on the room's network, but its host's address isn't known (%x)\n", rc);
        radio_idle();
        return false;
    }
    *host_addr = info.nodes[0].ip_addr.addr;
    LOG("[localplay] on the room's network, channel %d, signal %d of 3: this console %08x, its host %08x\n", info.common.channel, info.common.link_level,
        address.addr, *host_addr);
    return true;
}

void leave() {
    if (g_mode != WIRELESS) return;
    close_socket();
    std::lock_guard<std::mutex> lk(g_radio);
    radio_idle();
}

bool send(uint32_t to, const uint8_t *data, size_t size) {
    if (g_sock < 0 || !to) return false;
    send_raw(to, data, size);
    return true;
}

}  // namespace localplay

bool switch_ldn_taken() { return localplay::g_ldn; }  // (for share_switch.cpp)
