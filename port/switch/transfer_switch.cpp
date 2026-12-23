// A file server on the network while a game runs: Toronja Transfer's protocol (TCP port 28302), so a PC can fetch the log, send a new
// build or a setting, list the card, without closing the game and opening another program (tools: transferir.py, the bench's scripts).
// On when sdmc:/3ds-nx/switch.txt has "transfer = 1". One client at a time, one request after another, on a thread of its own at a low
// priority: idle, it costs nothing; sending or receiving, it takes what the card and the network give it.
//
// Requests (little-endian): "TTX1", u8 op, u16 path length, path (starts with '/', relative to the card, no ".."). Reply: u8 status, 0 for
// success and then the body; otherwise u16 length and a message. 0 PING: u64 free, u64 total, u16 length, a name. 1 LIST: u32 count,
// u32 bytes, then per entry u8 is a folder, u64 size, u64 time, u16 length, name. 2 PUT, u64 size: a status once the file is made, the
// size's bytes from the client, a status and the CRC-32 of what was written. 3 GET: u64 size, the bytes, the CRC-32. 4 DELETE: a file or
// an empty folder. 5 HASH: u64 size, the CRC-32 read back. 6 MKDIR: with every folder on the way.
#include <switch.h>

#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "rt.h"

bool switch_sockets();  // share_switch.cpp: the sockets, made once for whoever asks first

namespace xfer {
namespace {
constexpr u16 PORT = 28302;
constexpr u32 MAGIC = 0x31585454;  // "TTX1"
constexpr size_t BLOCK = 512 * 1024;

std::atomic<bool> running{false};
std::thread thread;
int listener = -1;

u32 crc_table[256];
void crc_init() {
    for (u32 i = 0; i < 256; i++) {
        u32 c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1;
        crc_table[i] = c;
    }
}
u32 crc_add(u32 crc, const u8 *p, size_t n) {
    crc = ~crc;
    while (n--) crc = crc_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
    return ~crc;
}

bool send_all(int fd, const void *data, size_t size) {
    const u8 *p = (const u8 *)data;
    while (size) {
        const ssize_t n = send(fd, p, size, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n, size -= (size_t)n;
    }
    return true;
}
bool recv_all(int fd, void *data, size_t size) {
    u8 *p = (u8 *)data;
    while (size) {
        const ssize_t n = recv(fd, p, size, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n, size -= (size_t)n;
    }
    return true;
}
bool reply_error(int fd, const std::string &text) {
    const u16 n = (u16)std::min<size_t>(text.size(), 1000);
    const u8 head[3] = {1, (u8)n, (u8)(n >> 8)};
    return send_all(fd, head, 3) && send_all(fd, text.data(), n);
}
bool reply_errno(int fd, int error, const char *what) { return reply_error(fd, std::string(what) + ": " + strerror(error)); }
bool reply_ok(int fd) {
    const u8 ok = 0;
    return send_all(fd, &ok, 1);
}

// "/a/b" -> "sdmc:/a/b"; empty if not allowed
std::string card_path(const std::string &p) {
    if (p.empty() || p[0] != '/' || (p + "/").find("/../") != std::string::npos || p.find('\\') != std::string::npos || p.find(':') != std::string::npos)
        return {};
    std::string out = "sdmc:" + p;
    while (out.size() > 6 && out.back() == '/') out.pop_back();
    return out;
}
void make_folders(const std::string &path, bool whole) {
    for (size_t i = 6; i < path.size(); i++)
        if (path[i] == '/') mkdir(path.substr(0, i).c_str(), 0777);
    if (whole) mkdir(path.c_str(), 0777);
}

bool do_ping(int fd) {
    u64 free_b = 0, total_b = 0;
    struct statvfs v {};
    if (statvfs("sdmc:/", &v) == 0) free_b = (u64)v.f_bavail * v.f_frsize, total_b = (u64)v.f_blocks * v.f_frsize;
    const std::string name = "3ds-nx (in a game) switch1";
    const u16 n = (u16)name.size();
    return reply_ok(fd) && send_all(fd, &free_b, 8) && send_all(fd, &total_b, 8) && send_all(fd, &n, 2) && send_all(fd, name.data(), n);
}

bool do_list(int fd, const std::string &path) {
    const std::string dir_path = path == "sdmc:" ? "sdmc:/" : path;
    DIR *d = opendir(dir_path.c_str());
    if (!d) return reply_errno(fd, errno, "opendir");
    std::vector<u8> out;
    u32 count = 0;
    while (const dirent *e = readdir(d)) {
        const std::string name = e->d_name;
        if (name == "." || name == "..") continue;
        u8 dir = e->d_type == DT_DIR;
        u64 size = 0, mtime = 0;
        struct stat st {};
        if (stat(((dir_path.back() == '/' ? dir_path : dir_path + "/") + name).c_str(), &st) == 0)
            dir = S_ISDIR(st.st_mode), size = (u64)st.st_size, mtime = (u64)st.st_mtime;
        const u16 n = (u16)name.size();
        out.push_back(dir);
        out.insert(out.end(), (u8 *)&size, (u8 *)&size + 8);
        out.insert(out.end(), (u8 *)&mtime, (u8 *)&mtime + 8);
        out.insert(out.end(), (const u8 *)&n, (const u8 *)&n + 2);
        out.insert(out.end(), name.begin(), name.end());
        count++;
    }
    closedir(d);
    const u32 bytes = (u32)out.size();
    return reply_ok(fd) && send_all(fd, &count, 4) && send_all(fd, &bytes, 4) && send_all(fd, out.data(), out.size());
}

bool do_put(int fd, const std::string &path, std::vector<u8> &buf) {
    u64 size = 0;
    if (!recv_all(fd, &size, 8)) return false;
    make_folders(path, false);
    const std::string part = path + ".ttpart";
    const int f = open(part.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (f < 0) {
        reply_errno(fd, errno, "create");
        return false;  // (the data that follows can't be told from a request: hang up)
    }
    if (size && ftruncate(f, (off_t)size) != 0) {  // (the whole size at once: a file growing block by block is what makes FAT slow)
        const int e = errno;
        close(f);
        unlink(part.c_str());
        reply_errno(fd, e, "reserve space");
        return false;
    }
    if (!reply_ok(fd)) {
        close(f);
        unlink(part.c_str());
        return false;
    }
    const u64 t0 = armGetSystemTick();
    u32 crc = 0;
    int werr = 0;
    for (u64 left = size; left;) {
        const size_t want = (size_t)std::min<u64>(left, BLOCK);
        if (!recv_all(fd, buf.data(), want)) {
            close(f);
            unlink(part.c_str());
            LOG("[xfer] PUT %s: connection lost\n", path.c_str());
            return false;
        }
        crc = crc_add(crc, buf.data(), want);
        if (!werr)
            for (size_t done = 0; done < want;) {
                const ssize_t n = write(f, buf.data() + done, want - done);
                if (n <= 0) {
                    werr = errno ? errno : EIO;
                    break;
                }
                done += (size_t)n;
            }
        left -= want;
    }
    if (close(f) != 0 && !werr) werr = errno ? errno : EIO;
    if (werr) {
        unlink(part.c_str());
        return reply_errno(fd, werr, "write");
    }
    unlink(path.c_str());
    if (rename(part.c_str(), path.c_str()) != 0) {
        const int e = errno;
        unlink(part.c_str());
        return reply_errno(fd, e, "rename");
    }
    const double s = armTicksToNs(armGetSystemTick() - t0) / 1e9;
    LOG("[xfer] PUT %s: %llu bytes, %.1f MB/s\n", path.c_str(), (unsigned long long)size, s > 0 ? size / 1048576.0 / s : 0.0);
    return reply_ok(fd) && send_all(fd, &crc, 4);
}

bool do_get(int fd, const std::string &path, bool data, std::vector<u8> &buf) {
    std::string whole;
    if (rt_log_read_whole(path, whole)) {  // the game's log, open for writing: its text as it is now
        const u64 size = whole.size();
        const u32 crc = crc_add(0, (const u8 *)whole.data(), whole.size());
        return reply_ok(fd) && send_all(fd, &size, 8) && (!data || send_all(fd, whole.data(), whole.size())) && send_all(fd, &crc, 4);
    }
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return reply_errno(fd, errno, "stat");
    if (S_ISDIR(st.st_mode)) return reply_error(fd, "is a folder");
    const int f = open(path.c_str(), O_RDONLY);
    if (f < 0) return reply_errno(fd, errno, "open");
    // (a file that grows while it's sent, the log: its size now, and only that much)
    const u64 size = (u64)st.st_size;
    if (!reply_ok(fd) || !send_all(fd, &size, 8)) {
        close(f);
        return false;
    }
    u32 crc = 0;
    for (u64 left = size; left;) {
        const size_t want = (size_t)std::min<u64>(left, BLOCK);
        size_t have = 0;
        while (have < want) {
            const ssize_t n = read(f, buf.data() + have, want - have);
            if (n <= 0) break;
            have += (size_t)n;
        }
        if (have < want) memset(buf.data() + have, 0, want - have);  // (shorter than it was: the promised size anyway)
        crc = crc_add(crc, buf.data(), want);
        if (data && !send_all(fd, buf.data(), want)) {
            close(f);
            return false;
        }
        left -= want;
    }
    close(f);
    return send_all(fd, &crc, 4);
}

bool do_delete(int fd, const std::string &path) {
    if (path == "sdmc:") return reply_error(fd, "not the whole card");
    struct stat st {};
    if (stat(path.c_str(), &st) != 0) return reply_errno(fd, errno, "stat");
    const bool dir = S_ISDIR(st.st_mode);
    if ((dir ? rmdir(path.c_str()) : unlink(path.c_str())) != 0) return reply_errno(fd, errno, dir ? "rmdir" : "delete");
    return reply_ok(fd);
}

void serve(int fd, std::vector<u8> &buf) {
    while (running) {
        pollfd p{fd, POLLIN, 0};
        const int r = poll(&p, 1, 250);
        if (r == 0) continue;
        if (r < 0) return;
        u8 head[7];
        if (!recv_all(fd, head, 7)) return;
        u32 magic;
        memcpy(&magic, head, 4);
        const u8 op = head[4];
        const u16 n = (u16)(head[5] | head[6] << 8);
        if (magic != MAGIC || n > 1024) return;
        std::string shown(n, '\0');
        if (n && !recv_all(fd, shown.data(), n)) return;
        if (op == 0) {
            if (!do_ping(fd)) return;
            continue;
        }
        const std::string path = card_path(shown);
        if (path.empty()) {
            reply_error(fd, "bad path");
            return;
        }
        bool ok = false;
        switch (op) {
        case 1: ok = do_list(fd, path); break;
        case 2: ok = do_put(fd, path, buf); break;
        case 3: ok = do_get(fd, path, true, buf); break;
        case 4: ok = do_delete(fd, path); break;
        case 5: ok = do_get(fd, path, false, buf); break;
        case 6:
            make_folders(path, true);
            ok = reply_ok(fd);
            break;
        default: reply_error(fd, "unknown request"); break;
        }
        if (!ok) return;
    }
}

void server() {
    std::vector<u8> buf(BLOCK);
    while (running) {
        pollfd p{listener, POLLIN, 0};
        if (poll(&p, 1, 500) <= 0) continue;
        const int fd = accept(listener, nullptr, nullptr);
        if (fd < 0) continue;
        int one = 1, size = 512 * 1024;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof size);
        timeval tv{30, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        serve(fd, buf);
        close(fd);
    }
}
}  // namespace

void start() {
    if (running) return;
    if (!switch_sockets()) {
        LOG("[xfer] no sockets: no file server\n");
        return;
    }
    crc_init();
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener < 0) return;
    int one = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(PORT);
    a.sin_addr.s_addr = INADDR_ANY;
    if (bind(listener, (sockaddr *)&a, sizeof a) != 0 || listen(listener, 2) != 0) {
        LOG("[xfer] port %u not free: no file server\n", PORT);
        close(listener);
        listener = -1;
        return;
    }
    running = true;
    thread = std::thread(server);
    u32 ip = gethostid();
    LOG("[xfer] file server on %u.%u.%u.%u:%u (Toronja Transfer's protocol)\n", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24, PORT);
}

void stop() {
    if (!running) return;
    running = false;
    if (thread.joinable()) thread.join();
    close(listener);
    listener = -1;
}
}  // namespace xfer
