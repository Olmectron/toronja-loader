#ifdef RECOMP_UNIVERSAL
#include "fetch_switch.h"

#include <switch.h>

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <vector>

#include "../direct/cover.h"
#include "rt.h"

bool switch_sockets();  // share_switch.cpp: the sockets, made once for whoever asks first
bool switch_sockets_made();
void switch_sockets_close();

namespace fetch {
namespace {

constexpr u64 k_patience = 12000;  // ms with nothing coming

u64 now_ms() { return armTicksToNs(armGetSystemTick()) / 1000000; }
bool not_yet(Result r) { return R_MODULE(r) == 123 && R_DESCRIPTION(r) == 204; }  // (the ssl service's: it would have to wait)
std::string failed(const char *what, Result r) {
    char b[96];
    snprintf(b, sizeof b, "%s (error %04d-%04d)", what, 2000 + R_MODULE(r), R_DESCRIPTION(r));
    return b;
}

}  // namespace

bool online() {
    if (R_FAILED(nifmInitialize(NifmServiceType_User))) return false;
    NifmInternetConnectionType type;
    NifmInternetConnectionStatus status;
    u32 strength;
    const Result r = nifmGetInternetConnectionStatus(&type, &strength, &status);
    nifmExit();
    return R_SUCCEEDED(r) && status == NifmInternetConnectionStatus_Connected;
}

struct Https::In {
    std::function<bool()> go_on;
    bool made = false, sockets = false, ssl = false, context = false, open = false;
    std::string host;
    int fd = -1;
    std::atomic<u32> looking{0};  // a name is being looked up: what cancels it
    SslContext ctx = {};
    SslConnection conn = {};

    // again while it isn't ready; false: it failed, it took too long, or nobody waits any more
    template <class Step> bool until(const char *what, Step step, std::string &why) {
        for (const u64 began = now_ms();;) {
            const Result r = step();
            if (R_SUCCEEDED(r)) return true;
            if (!not_yet(r)) return why = failed(what, r), false;
            if (!go_on()) return why = "stopped", false;
            if (now_ms() - began > k_patience) return why = std::string(what) + " (it took too long)", false;
            svcSleepThread(5000000);
        }
    }
    void close() {
        if (open) sslConnectionClose(&conn);
        if (fd >= 0) ::close(fd);
        open = false, fd = -1, host.clear();
    }
    bool reach(const std::string &name, std::string &why) {
        addrinfo hints = {}, *found = nullptr;
        hints.ai_family = AF_INET, hints.ai_socktype = SOCK_STREAM;
        looking = resolverGetCancelHandle();
        const int bad = go_on() ? getaddrinfo(name.c_str(), "443", &hints, &found) : -1;
        looking = 0;
        if (bad || !found) return why = "the address of " + name + " wasn't found", false;
        const sockaddr_in to = *(const sockaddr_in *)found->ai_addr;
        freeaddrinfo(found);
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return why = "no socket", false;
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        if (connect(fd, (const sockaddr *)&to, sizeof to) && errno != EINPROGRESS) return why = name + " doesn't answer", false;
        for (const u64 began = now_ms();;) {
            pollfd p = {fd, POLLOUT, 0};
            if (poll(&p, 1, 50) > 0) break;
            if (!go_on()) return why = "stopped", false;
            if (now_ms() - began > k_patience) return why = name + " doesn't answer", false;
        }
        int error = 0;
        socklen_t n = sizeof error;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) || error) return why = name + " doesn't answer", false;
        fcntl(fd, F_SETFL, flags);
        return true;
    }
    bool start(const std::string &name, std::string &why) {
        close();
        if (!made) {
            made = true;
            const bool there = switch_sockets_made();
            if (!switch_sockets()) return why = "there are no sockets", false;
            sockets = !there;
            Result r = sslInitialize(2);
            if (R_FAILED(r)) return why = failed("no ssl", r), false;
            ssl = true;
            if (R_FAILED(r = sslCreateContext(&ctx, SslVersion_Auto))) return why = failed("no ssl", r), false;
            context = true;
        }
        if (!context) return why = "there is no ssl", false;
        if (!reach(name, why)) return false;
        Result r = sslContextCreateConnection(&ctx, &conn);
        if (R_FAILED(r)) return why = failed("no ssl connection", r), false;
        open = true;
        // (the socket stays ours: nothing comes back but "there is none", which isn't an error)
        if (R_FAILED(r = sslConnectionSetOption(&conn, SslOptionType_DoNotCloseSocket, true))) return why = failed("ssl's socket", r), false;
        if (socketSslConnectionSetSocketDescriptor(&conn, fd) < 0 && errno != ENOENT) return why = failed("ssl's socket", socketGetLastResult()), false;
        if (R_FAILED(r = sslConnectionSetHostName(&conn, name.c_str(), (u32)name.size() + 1))) return why = failed("ssl's name", r), false;
        if (R_FAILED(r = sslConnectionSetIoMode(&conn, SslIoMode_NonBlocking))) return why = failed("ssl's waiting", r), false;
        if (!until("no secure connection", [&] { return sslConnectionDoHandshake(&conn, nullptr, nullptr, nullptr, 0); }, why)) {
            const Result cert = sslConnectionGetVerifyCertError(&conn);
            LOG("[fetch] %s: %s, its certificate: %x\n", name.c_str(), why.c_str(), cert);
            return false;
        }
        host = name;
        return true;
    }
    bool ask(const std::string &path, direct::HttpAnswer &a, std::string &why) {
        const std::string q = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nUser-Agent: ToronjaLoader\r\nAccept: */*\r\nAccept-Encoding: gzip\r\nConnection: keep-alive\r\n\r\n";
        for (size_t at = 0; at < q.size();) {
            u32 n = 0;
            if (!until("it couldn't be asked for", [&] { return sslConnectionWrite(&conn, q.data() + at, (u32)(q.size() - at), &n); }, why)) return false;
            at += n;
        }
        for (std::vector<char> b(32 << 10); !a.done && !a.bad;) {
            u32 n = 0;
            if (!until("it stopped coming", [&] { return sslConnectionRead(&conn, b.data(), (u32)b.size(), &n); }, why)) return false;
            n ? a.take(b.data(), n) : a.closed();
        }
        if (a.bad) why = "the answer makes no sense";
        return !a.bad;
    }
    ~In() {
        close();
        if (context) sslContextClose(&ctx);
        if (ssl) sslExit();
        if (sockets) switch_sockets_close();
    }
};

Https::Https(std::function<bool()> go_on) : in(std::make_unique<In>()) { in->go_on = std::move(go_on); }
Https::~Https() = default;
void Https::stop() {
    if (const u32 handle = in->looking) resolverCancel(handle);
}

int Https::get(const std::string &host, const std::string &path, std::string &body, std::string &why) {
    const u64 began = now_ms();
    for (int again = 0; again < 2; again++) {
        const bool kept = in->host == host;
        direct::HttpAnswer a;
        if ((kept || in->start(host, why)) && in->ask(path, a, why)) {
            LOG("[fetch] %d %s%s: %zu bytes, %d ms\n", a.status, host.c_str(), path.c_str(), a.body.size(), (int)(now_ms() - began));
            if (!a.keep) in->close();
            body.swap(a.body);
            return a.status;
        }
        in->close();
        if (!kept || !in->go_on()) break;  // (a connection kept may have been closed at the other end meanwhile: another, once)
    }
    LOG("[fetch] %s%s: %s\n", host.c_str(), path.c_str(), why.c_str());
    return 0;
}

}  // namespace fetch
#endif
