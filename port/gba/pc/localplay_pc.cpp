// The PC runner's link to others (runtime/localplay.h), to try the sessions with several programs on one PC: each has an address of its
// own, 127.0.0.1 to .4 (GBX_ADDR=n). GBX_LOSS: datagrams lost, in a hundred; GBX_DELAY: milliseconds each way.
// By the local wireless (GBX_WAY=1 in main.cpp) it takes the time a console's radio takes, hears of rooms only by looks around, and nothing
// goes to who isn't on the room's network.
// GBX_DEAF: milliseconds during which 1 and 2 don't hear of the rooms of 3 and 4, nor these of theirs (two pairs that meet late).
#include "../../../third_party/3dsrecomp/runtime/localplay.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace localplay {
namespace {
using Clock = std::chrono::steady_clock;
constexpr uint16_t k_port = 28330;
int sock = -1;
std::atomic<bool> quit{false};
std::thread rx;
Receiver receiver;
std::mutex mu;
std::vector<uint8_t> advert;
std::atomic<bool> hosting{false};
uint32_t host_key;
std::vector<std::pair<Found, Clock::time_point>> heard;
std::vector<std::pair<Found, Clock::time_point>> seen;  // by the last looks around
std::atomic<int> mode{2};
std::atomic<bool> on_net{false};
std::atomic<long long> look_until{0};
std::mutex radio;                                       // one thing at a time
std::thread looks;
long long ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }
void takes(int n) { std::this_thread::sleep_for(std::chrono::milliseconds(n * 3 / 4 + rand() % (n / 2 + 1))); }
struct Late {
    Clock::time_point at;
    uint32_t to;
    std::vector<uint8_t> d;
    bool operator<(const Late &o) const { return at > o.at; }
};
std::priority_queue<Late> late;
int env(const char *n, int v) { return getenv(n) ? atoi(getenv(n)) : v; }
const long long begun = ms();
bool refuses() { return mode == 1 && ms() - begun < env("GBX_DENY", 0); }  // flight mode, for so long
void raw(uint32_t to, const uint8_t *d, size_t n) {
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(k_port), a.sin_addr.s_addr = htonl(to);
    sendto(sock, d, n, 0, (sockaddr *)&a, sizeof a);
}
void loop() {
    auto beacon = Clock::now();
    std::vector<uint8_t> b(PACKET_MAX + 8);
    while (!quit) {
        pollfd p{sock, POLLIN, 0};
        const bool any = poll(&p, 1, 1) > 0;
        {
            std::lock_guard<std::mutex> lk(mu);
            while (!late.empty() && late.top().at <= Clock::now()) raw(late.top().to, late.top().d.data(), late.top().d.size()), late.pop();
            if (hosting && Clock::now() >= beacon) {
                beacon = Clock::now() + std::chrono::milliseconds(200);
                std::vector<uint8_t> m = {'U', 'D', 'S', 'B'};
                m.insert(m.end(), (uint8_t *)&host_key, (uint8_t *)&host_key + 4), m.insert(m.end(), advert.begin(), advert.end());
                for (uint32_t i = 1; i <= 4; i++) raw(0x7f000000 + i, m.data(), m.size());
            }
        }
        if (!any) continue;
        sockaddr_in f{};
        socklen_t fl = sizeof f;
        const ssize_t n = recvfrom(sock, b.data(), b.size(), MSG_DONTWAIT, (sockaddr *)&f, &fl);
        if (n < 5) continue;
        const uint32_t from = ntohl(f.sin_addr.s_addr);
        if (!memcmp(b.data(), "UDSB", 4)) {
            if ((from - 1) / 2 % 2 != (uint32_t)(env("GBX_ADDR", 1) - 1) / 2 && ms() - begun < env("GBX_DEAF", 0)) continue;
            Found r{};
            r.addr = from, r.advert_size = (uint16_t)(n - 8), memcpy(r.advert, b.data() + 8, (size_t)n - 8), memcpy(&r.token, b.data() + 4, 4);
            std::lock_guard<std::mutex> lk(mu);
            bool there = false;
            for (auto &h : heard)
                if (h.first.addr == from) h = {r, Clock::now()}, there = true;
            if (!there) heard.push_back({r, Clock::now()});
            continue;
        }
        receiver(from, b.data(), (size_t)n);
    }
}
void look_loop() {
    while (!quit) {
        std::this_thread::sleep_for(std::chrono::milliseconds(hosting ? 1500 + rand() % 1500 : 5));
        if (ms() >= look_until || (on_net && !hosting) || refuses()) continue;
        std::lock_guard<std::mutex> r(radio);
        takes(1000);
        std::lock_guard<std::mutex> lk(mu);
        for (auto &h : heard) {
            if (Clock::now() - h.second > std::chrono::milliseconds(300) || rand() % 4 == 0) continue;  // (one look in four misses it)
            bool there = false;
            for (auto &s : seen)
                if (s.first.addr == h.first.addr) s = h, there = true;
            if (!there) seen.push_back(h);
        }
    }
}
}  // namespace
void set_mode(int m) { mode = m; }
int began() { return 0; }
bool available() { return true; }
bool start(Receiver r) {
    receiver = r, quit = false;
    srand((unsigned)env("GBX_SEED", (int)getpid()));  // (which are lost)
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    int big = 1 << 20;
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(k_port), a.sin_addr.s_addr = htonl(0x7f000000 + (uint32_t)env("GBX_ADDR", 1));
    if (bind(sock, (sockaddr *)&a, sizeof a)) return close(sock), sock = -1, false;
    rx = std::thread(loop);
    if (mode == 1) takes(300), looks = std::thread(look_loop);
    return true;
}
void stop() {
    if (sock < 0) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    quit = true;
    rx.join();
    if (looks.joinable()) looks.join(), takes(300);
    close(sock), sock = -1;
    heard.clear(), seen.clear(), hosting = on_net = false;
}
const char *began_words() { return refuses() ? NO_WIRELESS : mode == 1 ? BY_WIRELESS : BY_NETWORK; }
bool host(uint32_t key, int, const uint8_t *d, size_t n) {
    if (refuses()) return false;
    if (mode == 1) {
        look_until = 0;
        std::lock_guard<std::mutex> r(radio);
        takes(500), on_net = true;
    }
    std::lock_guard<std::mutex> lk(mu);
    host_key = key, advert.assign(d, d + n);
    return hosting = true;
}
void set_advert(const uint8_t *d, size_t n) {
    std::lock_guard<std::mutex> lk(mu);
    advert.assign(d, d + n);
}
void unhost() {
    hosting = false;
    if (mode != 1) return;
    std::lock_guard<std::mutex> r(radio);
    takes(200), on_net = false;
}
size_t scan(uint32_t key, Found *out, size_t max) {
    std::lock_guard<std::mutex> lk(mu);
    size_t n = 0;
    look_until = ms() + 4000;
    for (auto &h : mode == 1 ? seen : heard)
        if (h.first.token == key && Clock::now() - h.second < std::chrono::seconds(mode == 1 ? 9 : 2) && n < max) out[n++] = h.first;
    return n;
}
bool join(const Found &r, uint32_t *at) {
    if (mode != 1) return *at = r.addr, true;
    look_until = 0;
    std::lock_guard<std::mutex> k(radio);
    takes(700);
    std::lock_guard<std::mutex> lk(mu);
    for (auto &h : heard)
        if (h.first.addr == r.addr && Clock::now() - h.second < std::chrono::milliseconds(300)) return *at = r.addr, on_net = true;
    return false;
}
void leave() {
    if (mode != 1) return;
    std::lock_guard<std::mutex> r(radio);
    takes(200), on_net = false;
}
bool send(uint32_t to, const uint8_t *d, size_t n) {
    if (mode == 1 && !on_net) return false;
    static const int loss = env("GBX_LOSS", 0), delay = env("GBX_DELAY", 0);
    if (loss && rand() % 100 < loss) return true;
    if (!delay) return raw(to, d, n), true;
    std::lock_guard<std::mutex> lk(mu);
    late.push({Clock::now() + std::chrono::milliseconds(delay + rand() % (delay / 4 + 1)), to, std::vector<uint8_t>(d, d + n)});
    return true;
}
}  // namespace localplay
