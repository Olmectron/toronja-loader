// A PC's link to other consoles for local play (runtime/localplay.h): the same as a console's "Local network" (port/switch/
// localplay_switch.cpp), so the two find each other. Several copies of the program on one PC do too: the first takes the port everyone
// uses, the others one of the next few, and each says what it says to all of them as well. Those have made-up addresses here: 126.0.x.y,
// the last two the port.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#ifdef DS_NET
#include <condition_variable>
#include <map>
#include <random>
#endif
#include <mutex>
#include <thread>
#include <vector>

#include "../card.h"
#include "localplay.h"

void rt_log(const char *fmt, ...);

namespace localplay {
void set_mode(int mode);

namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
constexpr uint16_t PORT = 28310;
constexpr int COPIES = 4;
constexpr uint8_t BEACON[4] = {'U', 'D', 'S', 'B'};  // a host's broadcast, then its key and its advert
constexpr uint32_t HERE = 126u << 24;                // another copy on this PC, and its port
constexpr auto HEARD_FOR = milliseconds(3000);

std::atomic<bool> g_on{false}, g_quit{false};
Receiver g_receiver;
bool g_started;
SOCKET g_sock = INVALID_SOCKET;
uint16_t g_port;
std::thread g_rx, g_worker;
std::vector<uint32_t> g_own;  // this PC's addresses

struct Heard {
    Found room;
    uint32_t key;
    Clock::time_point at;
};
std::mutex g_heard_mutex, g_host_mutex;
std::vector<Heard> g_heard;
bool g_hosting;
uint32_t g_host_key;
std::vector<uint8_t> g_advert;

// what the frontend tells the player (began): a PC has only the network
std::atomic<int> g_began{0};
std::atomic<long long> g_used{-1000000};
void used() {
    const long long t = std::chrono::duration_cast<milliseconds>(Clock::now().time_since_epoch()).count();
    if (t - g_used.exchange(t) > 30000) g_began++;
}

#ifdef DS_NET  // (a test's network: NET_DELAY=ms each way, up to half as much again, NET_LOSS=in a thousand, NET_STALL=ms every two seconds)
struct Late {
    Clock::time_point at;
    uint32_t to;
    std::vector<uint8_t> data;
};
std::mutex g_late_mutex;
std::condition_variable g_late_wake;
std::multimap<Clock::time_point, Late> g_late;
void send_now(uint32_t to, const uint8_t *data, size_t size);
void send_raw(uint32_t to, const uint8_t *data, size_t size) {
    static const double delay = getenv("NET_DELAY") ? atof(getenv("NET_DELAY")) : 0;
    static const int loss = getenv("NET_LOSS") ? atoi(getenv("NET_LOSS")) : 0;
    static const int stall = getenv("NET_STALL") ? atoi(getenv("NET_STALL")) : 0;
    if (!delay && !loss && !stall) return send_now(to, data, size);
    std::lock_guard<std::mutex> lk(g_late_mutex);
    static std::mt19937 rnd(GetCurrentProcessId());
    if ((int)(rnd() % 1000) < loss) return;
    static bool once = (std::thread([] {
                            std::unique_lock<std::mutex> l(g_late_mutex);
                            for (;;) {
                                if (g_late.empty()) { g_late_wake.wait(l); continue; }
                                const auto at = g_late.begin()->first;
                                if (Clock::now() < at) {
                                    l.unlock();
                                    while (Clock::now() < at) std::this_thread::yield();
                                    l.lock();
                                    continue;
                                }
                                const Late p = std::move(g_late.begin()->second);
                                g_late.erase(g_late.begin());
                                send_now(p.to, p.data.data(), p.data.size());
                            }
                        }).detach(), true);
    (void)once;
    static Clock::time_point last;
    const long long in = std::chrono::duration_cast<milliseconds>(Clock::now().time_since_epoch()).count() % 2000;  // (both sides' at once)
    const auto at = std::max(last, Clock::now() + std::chrono::microseconds((int)(delay * (1000 + rnd() % 500))) + milliseconds(std::max(0ll, stall - in)));
    last = at;  // (in order, as they nearly always are)
    g_late.insert({at, {at, to, std::vector<uint8_t>(data, data + size)}});
    g_late_wake.notify_one();
}
#define send_raw send_now
#endif
void send_raw(uint32_t to, const uint8_t *data, size_t size) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    const bool here = to >> 16 == HERE >> 16;
    a.sin_addr.s_addr = htonl(here ? INADDR_LOOPBACK : to);
    a.sin_port = htons(here ? (uint16_t)to : PORT);
    sendto(g_sock, (const char *)data, (int)size, 0, (sockaddr *)&a, sizeof a);
}
#undef send_raw

void rx_loop() {
    std::vector<uint8_t> buf(PACKET_MAX);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    while (!g_quit) {
        fd_set set;
        FD_ZERO(&set);
        FD_SET(g_sock, &set);
        timeval t{0, 100000};
        if (select(0, &set, nullptr, nullptr, &t) <= 0) continue;
        sockaddr_in from{};
        int fl = sizeof from;
        const int n = recvfrom(g_sock, (char *)buf.data(), (int)buf.size(), 0, (sockaddr *)&from, &fl);
        if (n < 5) continue;
        uint32_t addr = ntohl(from.sin_addr.s_addr);
        const uint16_t port = ntohs(from.sin_port);
        if (addr >> 24 == 127) {
            addr = HERE | port;
        } else if (std::find(g_own.begin(), g_own.end(), addr) != g_own.end()) {
            continue;  // (what this PC said to the network: its copies hear it the other way)
        }
        if (!memcmp(buf.data(), BEACON, 4)) {
            if (n < 8 || (size_t)n - 8 > ADVERT_MAX) continue;
            Found f{};
            uint32_t key;
            memcpy(&key, buf.data() + 4, 4);
            f.addr = addr, f.advert_size = (uint16_t)(n - 8);
            memcpy(f.advert, buf.data() + 8, (size_t)n - 8);
            std::lock_guard<std::mutex> lk(g_heard_mutex);
            auto it = std::find_if(g_heard.begin(), g_heard.end(), [&](const Heard &h) { return h.key == key && h.room.addr == addr; });
            if (it == g_heard.end()) g_heard.push_back({f, key, Clock::now()});
            else it->room = f, it->at = Clock::now();
            continue;
        }
        if (g_receiver) g_receiver(addr, buf.data(), (size_t)n);
    }
}

void worker_loop() {
    auto at = Clock::now();
    while (!g_quit) {
        std::this_thread::sleep_for(milliseconds(50));
        if (Clock::now() < at) continue;
        at = Clock::now() + milliseconds(250);
        std::vector<uint8_t> b;
        {
            std::lock_guard<std::mutex> lk(g_host_mutex);
            if (!g_hosting) continue;
            b.assign(BEACON, BEACON + 4);
            b.insert(b.end(), (const uint8_t *)&g_host_key, (const uint8_t *)&g_host_key + 4);
            b.insert(b.end(), g_advert.begin(), g_advert.end());
        }
        for (int i = 0; i < COPIES; i++)
            if (PORT + i != g_port) send_raw(HERE | (uint32_t)(PORT + i), b.data(), b.size());
        if (g_port != PORT) continue;  // (the others would answer the first copy)
        send_raw(INADDR_BROADCAST, b.data(), b.size());
        for (uint32_t own : g_own) send_raw(own | 0xff, b.data(), b.size());  // (each network's own, for one with several)
    }
}
}  // namespace

void set_mode(int mode) { g_on = mode != 0; }
bool available() { return g_on; }
int began() { return g_began; }
const char *began_words() { return BY_NETWORK; }

bool start(Receiver receiver) {
    if (g_started) return true;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return false;
    g_receiver = receiver;
    g_sock = socket(AF_INET, SOCK_DGRAM, 0);
    BOOL one = TRUE;
    setsockopt(g_sock, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof one);
    setsockopt(g_sock, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
    int big = 256 * 1024;
    setsockopt(g_sock, SOL_SOCKET, SO_RCVBUF, (const char *)&big, sizeof big);
    // (a datagram to a port nobody has any more would make the next receive fail)
    BOOL no = FALSE;
    DWORD got = 0;
    WSAIoctl(g_sock, _WSAIOW(IOC_VENDOR, 12) /* SIO_UDP_CONNRESET */, &no, sizeof no, nullptr, 0, &got, nullptr, nullptr);
    bool bound = false;
    for (int i = 0; i < COPIES && !bound; i++) {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        // (the other copies, and a test's: this PC's only, which Windows' firewall has nothing to ask about)
        a.sin_addr.s_addr = htonl(i || getenv("TORONJA_LOOPBACK") ? INADDR_LOOPBACK : INADDR_ANY);
        a.sin_port = htons((uint16_t)(PORT + i));
        if (!bind(g_sock, (sockaddr *)&a, sizeof a)) bound = true, g_port = (uint16_t)(PORT + i);
    }
    if (!bound) {
        rt_log("[localplay] no port (%d)\n", WSAGetLastError());
        closesocket(g_sock), g_sock = INVALID_SOCKET;
        WSACleanup();
        return false;
    }
    g_own.clear();
    char name[256];
    addrinfo want{}, *list = nullptr;
    want.ai_family = AF_INET;
    if (!gethostname(name, sizeof name) && !getaddrinfo(name, nullptr, &want, &list)) {
        for (addrinfo *i = list; i; i = i->ai_next) g_own.push_back(ntohl(((sockaddr_in *)i->ai_addr)->sin_addr.s_addr));
        freeaddrinfo(list);
    }
    g_quit = false;
    g_rx = std::thread(rx_loop), g_worker = std::thread(worker_loop);
    return g_started = true;
}

void stop() {
    if (!g_started) return;
    g_quit = true;
    g_rx.join(), g_worker.join();
    closesocket(g_sock), g_sock = INVALID_SOCKET;
    WSACleanup();
    g_hosting = g_started = false;
    g_heard.clear();
}

// A seed and a MAC of this PC's own, made once and kept beside the games; the name of the one using it
void identity(uint64_t *seed, uint16_t name[10], uint8_t mac[6]) {
    static const uint8_t k_mac[6] = {0x40, 0xF4, 0x07, 0x12, 0x34, 0x56};
    memset(name, 0, 20);
    *seed = 0;
    memcpy(mac, k_mac, 6);
    if (!g_on) return;
    static uint64_t id;
    if (!id) {
        const char *path = CARD "/3ds-nx/localplay_id.bin";
        if (FILE *f = fopen(path, "rb")) {
            if (fread(&id, 1, 8, f) != 8) id = 0;
            fclose(f);
        }
        if (!id) {
            BCryptGenRandom(nullptr, (PUCHAR)&id, sizeof id, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            id |= 1;
            if (FILE *f = fopen(path, "wb")) fwrite(&id, 1, 8, f), fclose(f);
        }
    }
    *seed = id;
    wchar_t who[257];
    DWORD n = 257;
    if (GetUserNameW(who, &n))
        for (int i = 0; i < 10 && who[i]; i++) name[i] = (uint16_t)who[i];
    // (another copy of the program on this PC, with the same folder, is another player)
    static int copy = -1;
    for (int i = 0; copy < 0 && i < COPIES; i++) {
        char n[32];
        snprintf(n, sizeof n, "Local\\toronja-loader-%d", i);
        HANDLE h = CreateMutexA(nullptr, FALSE, n);  // (kept until the program ends)
        if (h && GetLastError() != ERROR_ALREADY_EXISTS) copy = i;
        else if (h) CloseHandle(h);
    }
    mac[3] = (uint8_t)(id >> 8), mac[4] = (uint8_t)(id >> 24), mac[5] = (uint8_t)((id >> 40) + (copy > 0 ? copy : 0));
}

bool host(uint32_t key, int, const uint8_t *advert, size_t size) {
    if (!g_started) return false;
    used();
    std::lock_guard<std::mutex> lk(g_host_mutex);
    g_host_key = key, g_hosting = true;
    g_advert.assign(advert, advert + std::min(size, ADVERT_MAX));
    return true;
}
void set_advert(const uint8_t *advert, size_t size) {
    std::lock_guard<std::mutex> lk(g_host_mutex);
    g_advert.assign(advert, advert + std::min(size, ADVERT_MAX));
}
void unhost() {
    std::lock_guard<std::mutex> lk(g_host_mutex);
    g_hosting = false;
}

size_t scan(uint32_t key, Found *out, size_t max) {
    used();
    std::lock_guard<std::mutex> lk(g_heard_mutex);
    const auto now = Clock::now();
    g_heard.erase(std::remove_if(g_heard.begin(), g_heard.end(), [&](const Heard &h) { return now - h.at > HEARD_FOR; }), g_heard.end());
    size_t n = 0;
    for (const Heard &h : g_heard)
        if (h.key == key && n < max) out[n++] = h.room;
    return n;
}
bool join(const Found &room, uint32_t *host_addr) { return (*host_addr = room.addr) != 0; }
void leave() {}
bool send(uint32_t to, const uint8_t *data, size_t size) {
    if (g_sock == INVALID_SOCKET || !to) return false;
    send_raw(to, data, size);
    return true;
}

}  // namespace localplay
