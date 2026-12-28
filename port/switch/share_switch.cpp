// Screen sharing: one of the 3DS's screens (or both) goes to another console as pictures, and that console's pad and touches come back.
// The protocol is Toronja's GameShare (github.com/Olmectron/toronja, src/citra_switch/game_share.h), so its receiver, toronja-link.nro,
// is this one's too: UDP port 28300, every packet "DKGS" and a type byte, little endian.
//   1 HELLO   receiver -> host   u8 screen (0 top, 1 bottom, 2 both: top above bottom in 400x480), u8 jpeg quality, u8 max fps,
//                                 then optionally u8 flags (1: the sound too). Once a second: it is also the keep-alive.
//   2 INPUT   receiver -> host   u32 seq, u32 buttons (bit n: A B X Y Up Down Left Right L R + - ZL ZR L3 R3), s16 stick x, y,
//                                 u8 touching, u16 touch x, y (320x240), then optionally s16 right stick x, y, u32 newest frame seen,
//                                 u8 has motion + 6 floats, u16 frames received whole, then optionally u8 touch-downs so far (wrapping),
//                                 u16 x, y of the newest one (newer receivers: a tap whose datagrams were lost, or that began and
//                                 ended between two of them, is still seen)
//   3 FRAME   host -> receiver   u32 frame id, u16 chunk, u16 chunks, u32 jpeg size, u16 width, u16 height, u8 screen, <= 1200 bytes
//   4 WELCOME host -> receiver   u16 width, u16 height, u8 screen
//   5 COMMAND receiver -> host   u8 what, u8 value: 1 the screen the host shows (0 its layout, 1 top, 2 bottom), 2 host FPS counter,
//                                 3 the host's in-game menu
//   6 AUDIO   host -> receiver   u32 seq, u16 frames (160), s16 stereo at 32728 Hz
//   7 STATUS  host -> receiver   u8 flags (2 sound is being sent, 4 host FPS counter on, 8 host allows sound), u8 host screen, u8 game fps
//   (7 STATUS's flags also have 1: the game wants an amiibo)
//   8 AMIIBO  receiver -> host   libnx NfpData (0x298), UID (7), u16 character, u8 variant, u8 type, u16 model, u8 series: the figure
//                                 put on the receiver's reader while the game wanted one
//   9 AMIIBO WRITE host -> receiver  u32 request, u8 what (0 write the app area, 1 create it), u32 access id, UID (7), u16 size,
//                                 the app area's bytes. Sent again until answered: the receiver does a request once and answers
//                                 every copy of it
//  10 AMIIBO DONE  receiver -> host  u32 request, u8 result (0 written, 1 that figure isn't on the reader, 2 failed, 3 another
//                                 access id's area, 4 no area yet, 5 an area already)
// The link is the network the console is on, or one this console makes (local wireless, LDN: the receiver must run as the same title,
// both through the same game's title takeover, for the system to let it join).
#include <switch.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "jpeg_enc.h"
#include "rt.h"
#include "share_switch.h"

// the sockets, made once for whoever asks first (sharing, the file server: transfer_switch.cpp)
static int sockets_state;  // 0 not tried, 1 made, 2 failed
void switch_sockets_close() {
    if (sockets_state == 1) socketExit();
    sockets_state = 0;
}
bool switch_ldn_taken();  // localplay_switch.cpp: the game's own local play has the local wireless
bool switch_sockets_made() { return sockets_state == 1; }
bool switch_sockets() {
    int &state = sockets_state;
    if (!state) {
        const Result rc = socketInitializeDefault();
        state = R_SUCCEEDED(rc) ? 1 : 2;
        if (state == 2) LOG("[switch] no sockets (%x)\n", rc);
    }
    return state == 1;
}

namespace share {
namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
constexpr u16 PORT = 28300;
constexpr size_t HEADER = 5, CHUNK = 1200, AUDIO_FRAMES = 160;  // (CHUNK is fixed: receivers place a piece at index * 1200)
constexpr u16 LDN_SCENE_ID = 0x4453;  // Toronja's: its receiver looks for this network
constexpr u8 LDN_PASSPHRASE[16] = {0x44, 0x65, 0x6b, 0x6f, 0x70, 0x6f, 0x6e, 0x47, 0x61, 0x6d, 0x65, 0x53, 0x68, 0x61, 0x72, 0x65};
// A 3DS game looks at the touch screen once a frame (30 or 60 times a second) and sees only where it is at that moment. A tap that
// reaches this console shorter than that - its datagrams bunched up by the Wi-Fi, or the touch released in the next one - can fall
// between two of the game's looks and never happen for it, so a remote touch is held at least this long, a press a little less.
constexpr auto MIN_TOUCH = milliseconds(70), MIN_PRESS = milliseconds(50);

std::mutex m;  // guards the receiver's state and the frame handed over
std::condition_variable wake;  // the sender: a frame or sound to send, or time to stop
bool client_active;
sockaddr_in client_addr;
u8 want_screen = 1, want_quality = 80, want_fps = 30;
bool want_audio, audio_wake;
Clock::time_point client_seen, input_when, last_capture;
Pad pad;
// the guards on the receiver's input: the newest INPUT taken, the touch-downs it has counted, and when a touch or press began here
u32 input_seq;
bool seq_known, taps_known;
u8 taps;
Clock::time_point touch_at, press_at[16];
u16 touch_x, touch_y;
bool capture_pending;  // the GPU thread was asked for a frame and hasn't handed it over
std::vector<u8> ready;
int ready_w, ready_h, ready_screen;
bool frame_ready;

std::atomic<bool> running{false}, broken{false};
std::atomic<int> link_state{0};
std::atomic<u32> acked{0}, completed{0}, fps_cap{30}, game_fps{0};
std::atomic<bool> ack_seen{false}, completed_seen{false}, menu_request{false}, fps_shown{false}, audio_on{false};
std::atomic<int> layout_request{-1}, fps_request{-1}, host_layout{0};
std::thread thread;
int mode_now;
u32 cores;  // (use_cores)

void go_to_cores(int priority) {
    if (cores) svcSetThreadCoreMask(CUR_THREAD_HANDLE, __builtin_ctz(cores), cores), svcSetThreadPriority(CUR_THREAD_HANDLE, priority);
}

// the receiver's amiibo (m held): the one it read, not taken yet; and a write asked of it, sent by the sender until answered
std::atomic<bool> amiibo_wanted{false};
bool amiibo_pending;
RemoteAmiibo amiibo_read;
std::condition_variable write_cv;
std::vector<u8> write_packet;   // empty: none
u32 write_id, write_done_id;
int write_result;

std::mutex audio_m;
std::deque<std::array<s16, AUDIO_FRAMES * 2>> audio_q;
std::array<s16, AUDIO_FRAMES * 2> audio_part;
size_t audio_fill;

u16 rd16(const u8 *p) { return (u16)(p[0] | p[1] << 8); }
u32 rd32(const u8 *p) { return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }
void wr16(u8 *p, u16 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8); }
void wr32(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8), p[2] = (u8)(v >> 16), p[3] = (u8)(v >> 24); }
void head(u8 *p, u8 type) { memcpy(p, "DKGS", 4), p[4] = type; }

// (m held) a receiver that's new, or gone: nothing of the last one's input carries over
void forget_input() {
    pad = {};
    seq_known = taps_known = false;
    touch_at = {};
    for (auto &t : press_at) t = {};
}

// Everything the network made, undone, in order. Each step is refused harmlessly when it doesn't apply (the network never made, say).
void ldn_close() {
    ldnDestroyNetwork();
    ldnCloseAccessPoint();
    ldnExit();
}

bool ldn_host() {
    if (switch_ldn_taken()) {  // (one network at a time: making this one would end the game's)
        LOG("[share] the game's local play has the local wireless\n");
        return false;
    }
    Result rc = ldnInitialize(LdnServiceType_User);
    LOG("[share] ldnInitialize: %x\n", rc);
    if (R_FAILED(rc)) return false;
    // Left in another state by a run that didn't finish (a crash): back to the start, or opening the access point is refused.
    if (LdnState st; R_SUCCEEDED(ldnGetState(&st)) && st != LdnState_Initialized) {
        LOG("[share] local wireless was left in state %d: closing that first\n", (int)st);
        ldnDestroyNetwork();
        ldnCloseAccessPoint();
        ldnDisconnect();
        ldnCloseStation();
    }
    rc = ldnSetProtocol(LdnProtocol_Unknown3);  // (a Switch 1 and a Switch 2 together need it; refused elsewhere, harmlessly)
    rc = ldnOpenAccessPoint();
    LOG("[share] ldnOpenAccessPoint: %x\n", rc);
    if (R_FAILED(rc)) {
        ldnExit();
        return false;
    }
    LdnSecurityConfig security{};
    security.security_mode = LdnSecurityMode_Product;
    security.passphrase_size = sizeof LDN_PASSPHRASE;
    memcpy(security.passphrase, LDN_PASSPHRASE, sizeof LDN_PASSPHRASE);
    LdnUserConfig user{};
    strncpy(user.user_name, "3ds-nx", sizeof user.user_name - 1);
    LdnNetworkConfig network{};
    network.intent_id.local_communication_id = -1;  // the title this runs as: the receiver's must be the same
    network.intent_id.scene_id = LDN_SCENE_ID;
    network.channel = 0;
    network.node_count_max = 2;
    network.local_communication_version = 0;
    rc = ldnCreateNetwork(&security, &user, &network);
    LOG("[share] ldnCreateNetwork: %x\n", rc);
    if (R_FAILED(rc)) {
        ldnCloseAccessPoint();
        ldnExit();
        return false;
    }
    LdnIpv4Address address{};
    LdnSubnetMask mask{};
    rc = ldnGetIpv4Address(&address, &mask);
    LOG("[share] local wireless network made, address %08x (%x)\n", address.addr, rc);
    return true;
}

void on_packet(int sock, const u8 *data, size_t size, const sockaddr_in &from) {
    if (size < HEADER || memcmp(data, "DKGS", 4)) return;
    const u8 type = data[4], *body = data + HEADER;
    const size_t n = size - HEADER;
    const auto now = Clock::now();
    if (type == 1 && n >= 3) {
        u8 screen;
        bool fresh;
        {
            std::lock_guard<std::mutex> lk(m);
            fresh = !client_active || client_addr.sin_addr.s_addr != from.sin_addr.s_addr || client_addr.sin_port != from.sin_port;
            if (fresh) forget_input();
            client_active = true;
            client_addr = from;
            want_screen = screen = body[0] <= 2 ? body[0] : 1;  // (3, Toronja's library picture: there is none here; the bottom screen)
            want_quality = body[1];
            want_fps = std::clamp<u8>(body[2], 5, 60);
            want_audio = n >= 4 && (body[3] & 1);
            client_seen = now;
        }
        if (fresh) {
            ack_seen = completed_seen = false;
            link_state = 2;
            LOG("[share] a receiver connected from %s:%u, for %s\n", inet_ntoa(from.sin_addr), ntohs(from.sin_port),
                screen == 2 ? "both screens" : screen == 1 ? "the bottom screen" : "the top screen");
        }
        u8 reply[HEADER + 5];
        head(reply, 4);
        wr16(reply + HEADER, screen == 1 ? 320 : 400);
        wr16(reply + HEADER + 2, screen == 2 ? 480 : 240);
        reply[HEADER + 4] = screen;
        sendto(sock, reply, sizeof reply, 0, (const sockaddr *)&from, sizeof from);
    } else if (type == 2 && n >= 17) {
        bool acted;
        {
            std::lock_guard<std::mutex> lk(m);
            if (!client_active || client_addr.sin_addr.s_addr != from.sin_addr.s_addr) return;
            client_seen = now;
            // Datagrams can arrive out of order, or twice: an older one would undo a newer press or touch, and the touch the game sees
            // would flicker. (One far behind is a receiver that started counting from 1 again.)
            const u32 seq = rd32(body);
            if (seq_known && (s32)(seq - input_seq) <= 0 && input_seq - seq < 1000) return;
            seq_known = true, input_seq = seq;
            input_when = now;
            const Pad before = pad;
            pad.buttons = rd32(body + 4);
            pad.lx = (s16)rd16(body + 8), pad.ly = (s16)rd16(body + 10);
            pad.touching = body[12] != 0;
            pad.tx = rd16(body + 13), pad.ty = rd16(body + 15);
            pad.rx = n >= 21 ? (s16)rd16(body + 17) : 0, pad.ry = n >= 21 ? (s16)rd16(body + 19) : 0;
            pad.has_motion = n >= 50 && body[25] != 0;
            if (pad.has_motion) memcpy(pad.motion, body + 26, sizeof pad.motion);
            const u32 pressed = pad.buttons & ~before.buttons;
            for (int i = 0; i < 16; i++)
                if (pressed >> i & 1) press_at[i] = now;
            const bool down = pad.touching && !before.touching;
            if (down) touch_at = now;
            if (pad.touching) touch_x = pad.tx, touch_y = pad.ty;
            if (n >= 57) {
                // The receiver counts its touch-downs. One more than before with no touch seen begin: the datagram that had it was lost,
                // or the whole tap fell between two. It's played here as a tap where it was.
                const u8 count = body[52];
                if (taps_known && count != taps && !down && !pad.touching) touch_at = now, touch_x = rd16(body + 53), touch_y = rd16(body + 55);
                taps = count, taps_known = true;
            }
            acted = pad.buttons != before.buttons || pad.touching || abs(pad.lx) > 8000 || abs(pad.ly) > 8000;
        }
        if (n >= 25) acked = rd32(body + 21), ack_seen = true;
        if (n >= 52) completed = rd16(body + 50), completed_seen = true;
        static Clock::time_point last_report;  // played from the other console: this one's screen mustn't dim
        if (acted && now - last_report > std::chrono::seconds(1)) {
            last_report = now;
            appletReportUserIsActive();
        }
    } else if (type == 8 && n >= 0x298 + 14) {
        std::lock_guard<std::mutex> lk(m);
        if (!client_active || client_addr.sin_addr.s_addr != from.sin_addr.s_addr) return;
        const u8 *t = body + 0x298;
        memcpy(amiibo_read.nfp, body, 0x298);
        memcpy(amiibo_read.uid, t, 7);
        amiibo_read.character = rd16(t + 7), amiibo_read.variant = t[9], amiibo_read.type = t[10];
        amiibo_read.model = rd16(t + 11), amiibo_read.series = t[13];
        amiibo_pending = true;
        LOG("[share] an amiibo read on the receiver's reader\n");
    } else if (type == 10 && n >= 5) {
        std::lock_guard<std::mutex> lk(m);
        if (!write_packet.empty() && rd32(body) == write_id) {
            write_done_id = write_id, write_result = body[4];
            write_packet.clear();
            write_cv.notify_all();
        }
    } else if (type == 5 && n >= 2) {
        if (body[0] == 1 && body[1] <= 2) layout_request = body[1];
        else if (body[0] == 2) fps_request = body[1] ? 1 : 0;
        else if (body[0] == 3) menu_request = true;
    }
}

// The receiver's datagrams, on a thread of their own: the sender spends milliseconds on each picture, and input waiting behind it was
// late, and a tap's press and release then went through back to back, too close together for the game to see the press.
void listen_thread(int sock) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);  // above the game's threads (0x3B): it only wakes for a datagram, and does little
    go_to_cores(0x2C);
    u8 in[1024];
    int errors = 0;
    while (running && !broken) {
        pollfd pfd{sock, POLLIN, 0};
        const int r = poll(&pfd, 1, 25);
        if (r < 0 || (r > 0 && (pfd.revents & (POLLERR | POLLNVAL)) && !(pfd.revents & POLLIN))) {
            // only errors for a second: the network is gone under the socket (the console slept, say); the session is made again
            if (++errors >= 40) {
                LOG("[share] the socket fails (%d): starting the link again\n", errno);
                broken = true;
            }
            std::this_thread::sleep_for(milliseconds(25));
            continue;
        }
        errors = 0;
        for (int i = 0; r > 0 && i < 64; i++) {  // everything that has arrived, not one a wake-up
            sockaddr_in from{};
            socklen_t from_len = sizeof from;
            const ssize_t got = recvfrom(sock, in, sizeof in, 0, (sockaddr *)&from, &from_len);
            if (got <= 0) break;
            on_packet(sock, in, (size_t)got, from);
        }
    }
    wake.notify_all();
}

// One datagram of a picture. With the send buffer full it waits a little for room instead of giving up on the rest: a frame missing any
// of its pieces is lost whole, and the ones already sent with it were for nothing.
bool send_piece(int sock, const u8 *p, size_t len, const sockaddr_in &to, Clock::time_point deadline) {
    for (;;) {
        if (sendto(sock, p, len, 0, (const sockaddr *)&to, sizeof to) >= 0) return true;
        if ((errno != EAGAIN && errno != EWOULDBLOCK && errno != ENOBUFS) || Clock::now() >= deadline || !running) return false;
        std::this_thread::sleep_for(milliseconds(1));
    }
}

// One link: the local wireless network if asked for, the socket, the listener; then pictures and sound until stopped or the link breaks.
void session(bool wireless) {
    broken = false;
    if (wireless && !ldn_host()) {
        LOG("[share] no local wireless network: not sharing\n");
        link_state = 3;
        return;
    }
    const int sock = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (sock < 0 || bind(sock, (const sockaddr *)&addr, sizeof addr) < 0) {
        LOG("[share] no UDP socket on port %u (%d): not sharing\n", PORT, errno);
        if (sock >= 0) close(sock);
        if (wireless) ldn_close();
        link_state = 3;
        return;
    }
    // A send buffer that holds a picture of both screens and some sound, and doesn't block: what doesn't fit within a frame's time is
    // dropped, not delivered late.
    const int send_buffer = 128 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof send_buffer);
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
    link_state = 1;
    LOG("[share] waiting for a receiver on UDP port %u (%s)\n", PORT, wireless ? "local wireless" : "the console's network");
    std::thread listener(listen_thread, sock);

    std::vector<u8> frame, jpeg, packet(HEADER + 17 + CHUNK);
    u32 frame_id = 0, audio_seq = 0;
    auto last_status = Clock::now(), last_sent = Clock::now(), adapt_checked = Clock::now(), stat_start = Clock::now();
    auto ldn_checked = Clock::now();
    u64 held_total = 0, adapt_held = 0, stat_bytes = 0, stat_encode_us = 0;
    u32 adapt_sent = 0, stat_frames = 0, stat_cut = 0;
    u16 adapt_done = 0;
    int level = 0, calm = 0;
    while (running && !broken) {
        sockaddr_in to{};
        bool active, audio;
        int w = 0, h = 0, screen = 0, quality = 80;
        bool have = false;
        {
            std::unique_lock<std::mutex> lk(m);
            // woken by a frame or sound handed over; otherwise often enough for the status and the receiver's timeout
            wake.wait_for(lk, milliseconds(50), [] { return frame_ready || audio_wake || !running || broken; });
            audio_wake = false;
            if (client_active && Clock::now() - client_seen > std::chrono::seconds(3)) {
                client_active = false;
                forget_input();
                capture_pending = false;
                link_state = 1;
                LOG("[share] the receiver went quiet: waiting for one again\n");
            }
            active = client_active;
            to = client_addr;
            static Clock::time_point write_sent;
            if (active && !write_packet.empty() && Clock::now() - write_sent > milliseconds(300)) {
                write_sent = Clock::now();
                sendto(sock, write_packet.data(), write_packet.size(), 0, (const sockaddr *)&to, sizeof to);
            }
            audio = active && want_audio;
            if (frame_ready) {
                frame_ready = false;
                if (active) frame.swap(ready), w = ready_w, h = ready_h, screen = ready_screen, quality = want_quality, have = true;
            }
        }
        // The system can take the local network down under this (the console slept, wireless turned off): say so and make it again,
        // instead of waiting on a network nobody can join.
        if (wireless && Clock::now() - ldn_checked >= std::chrono::seconds(1)) {
            ldn_checked = Clock::now();
            LdnState st;
            if (const Result rc = ldnGetState(&st); R_FAILED(rc) || st != LdnState_AccessPointCreated || switch_ldn_taken()) {
                LOG("[share] the local wireless network is gone (state %d, %x): making it again\n", R_FAILED(rc) ? -1 : (int)st, rc);
                broken = true;
                break;
            }
        }
        audio_on = audio;
        if (audio) {
            for (int burst = 0; burst < 16; burst++) {
                u8 out[HEADER + 6 + AUDIO_FRAMES * 4];
                {
                    std::lock_guard<std::mutex> lk(audio_m);
                    if (audio_q.empty()) break;
                    memcpy(out + HEADER + 6, audio_q.front().data(), AUDIO_FRAMES * 4);
                    audio_q.pop_front();
                }
                head(out, 6);
                wr32(out + HEADER, ++audio_seq);
                wr16(out + HEADER + 4, (u16)AUDIO_FRAMES);
                sendto(sock, out, sizeof out, 0, (const sockaddr *)&to, sizeof to);
            }
        } else {
            std::lock_guard<std::mutex> lk(audio_m);
            audio_q.clear();
            audio_fill = 0;
        }
        if (active && Clock::now() - last_status > milliseconds(400)) {
            last_status = Clock::now();
            u8 out[HEADER + 3];
            head(out, 7);
            out[HEADER] = (u8)((amiibo_wanted ? 1 : 0) | (audio ? 2 : 0) | (fps_shown ? 4 : 0) | 8);
            out[HEADER + 1] = (u8)host_layout.load();
            out[HEADER + 2] = (u8)std::min<u32>(game_fps, 255);
            sendto(sock, out, sizeof out, 0, (const sockaddr *)&to, sizeof to);
        }
        if (!have) continue;

        // The receiver says the newest frame it has seen. When it falls behind the link isn't keeping up: frames are held back instead
        // of queued (queued frames are what turns into seconds of delay), one sent now and then to see whether it has recovered.
        if (ack_seen && frame_id - acked > 3 && Clock::now() - last_sent < milliseconds(250)) {
            held_total++;
            continue;
        }
        // Once a second, how the link is doing: a frame is some ten datagrams and is lost with any of them, so while the link struggles
        // the picture gets coarser and slower instead of late.
        if (const auto now = Clock::now(); now - adapt_checked >= std::chrono::seconds(1)) {
            adapt_checked = now;
            bool struggling = held_total - adapt_held >= 4;
            adapt_held = held_total;
            if (completed_seen) {
                const u16 done = (u16)completed.load();
                const u32 arrived = (u16)(done - adapt_done), sent = frame_id - adapt_sent;
                struggling = struggling || (sent >= 10 && arrived + 3 < sent * 85 / 100);
                adapt_done = done;
            }
            adapt_sent = frame_id;
            if (struggling) level = std::min(level + 1, 3), calm = 0;
            else if (level > 0 && ++calm >= 4) level--, calm = 0;
            fps_cap = level >= 2 ? 20 : 30;
        }
        static constexpr int k_step[4] = {0, 22, 38, 50};
        quality = std::clamp(quality - k_step[level], 28, 95);

        const auto e0 = Clock::now();
        jpeg_enc::encode(frame.data(), w, h, true, quality, jpeg);  // (glReadPixels' rows: bottom to top)
        stat_encode_us += (u64)std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - e0).count();
        frame_id++;
        const u16 chunks = (u16)((jpeg.size() + CHUNK - 1) / CHUNK);
        // until the next frame is due: a picture later than that is no use, the next one is on its way
        const auto deadline = Clock::now() + milliseconds(1000 / std::max<u32>(fps_cap, 1));
        for (u16 i = 0; i < chunks; i++) {
            const size_t off = (size_t)i * CHUNK, len = std::min(CHUNK, jpeg.size() - off);
            u8 *p = packet.data();
            head(p, 3);
            wr32(p + HEADER, frame_id);
            wr16(p + HEADER + 4, i);
            wr16(p + HEADER + 6, chunks);
            wr32(p + HEADER + 8, (u32)jpeg.size());
            wr16(p + HEADER + 12, (u16)w);
            wr16(p + HEADER + 14, (u16)h);
            p[HEADER + 16] = (u8)screen;
            memcpy(p + HEADER + 17, jpeg.data() + off, len);
            if (!send_piece(sock, p, HEADER + 17 + len, to, deadline)) {  // the link can't take it: the rest is dropped, and it counts
                held_total++, stat_cut++;
                break;
            }
        }
        last_sent = Clock::now();
        stat_frames++;
        stat_bytes += jpeg.size();
        if (const auto now = Clock::now(); now - stat_start >= std::chrono::seconds(10)) {
            const double s = std::chrono::duration<double>(now - stat_start).count();
            LOG("[share] %.1f frames a second, %u KB/s, %u bytes a frame, %.1f ms to encode one, quality %d (link level %d), %u cut short\n",
                stat_frames / s, (u32)(stat_bytes / s / 1024), (u32)(stat_bytes / stat_frames), stat_encode_us / 1000.0 / stat_frames,
                quality, level, stat_cut);
            stat_frames = stat_cut = 0, stat_bytes = stat_encode_us = 0;
            stat_start = now;
        }
    }
    broken = broken || !running;  // (the listener stops on either)
    listener.join();
    close(sock);
    if (wireless) switch_ldn_taken() ? ldnExit() : ldn_close();  // (the game's local play took it meanwhile: its network isn't this one's to end)
    {
        std::lock_guard<std::mutex> lk(m);
        client_active = false;
        capture_pending = frame_ready = false;
        forget_input();
    }
    audio_on = false;
}

void network_thread() {
    go_to_cores(0x2D);
    const bool wireless = mode_now == WIRELESS;
    for (int attempt = 0; running; attempt++) {
        if (attempt) {
            // A link that couldn't start or broke is tried again (wireless switched back on, the console woken), more seldom as it goes
            // on failing. The state meanwhile is 3, so the menu says it isn't working.
            if (link_state != 3) link_state = 3;
            const auto until = Clock::now() + std::chrono::seconds(attempt <= 5 ? 3 : 30);
            std::unique_lock<std::mutex> lk(m);
            wake.wait_until(lk, until, [] { return !running; });
            if (!running) break;
        }
        session(wireless);
        if (link_state != 3 && running) attempt = 0;  // (it worked for a while: the next try comes soon)
    }
    audio_on = false;
    link_state = 0;
    LOG("[share] stopped\n");
}
}  // namespace

void use_cores(uint32_t mask) { cores = mask; }

void start(int mode) {
    stop();
    if (mode != NETWORK && mode != WIRELESS) return;
    if (!switch_sockets()) {
        LOG("[share] no sockets: not sharing\n");
        link_state = 3;
        return;
    }
    mode_now = mode;
    running = true;
    thread = std::thread(network_thread);
}

void stop() {
    {
        std::lock_guard<std::mutex> lk(m);  // (so the sender can't miss it between looking and waiting)
        running = false;
    }
    wake.notify_all();
    if (thread.joinable()) thread.join();
    link_state = 0;
}

int state() { return link_state; }

bool wants_frame(int *screen) {
    std::lock_guard<std::mutex> lk(m);
    if (!client_active || capture_pending || frame_ready) return false;
    const u32 fps = std::min<u32>({want_fps, fps_cap.load(), 30u});
    const auto now = Clock::now();
    if (now - last_capture < std::chrono::microseconds(1000000 / fps - 2000)) return false;
    last_capture = now;
    capture_pending = true;
    *screen = want_screen;
    return true;
}

void submit_frame(const u8 *rgba, int w, int h, int screen) {
    // copied outside the lock (up to 750 KB): the input thread takes the same lock 234 times a second
    static std::vector<u8> incoming;  // (only the GPU thread calls this)
    if (rgba) incoming.assign(rgba, rgba + (size_t)w * h * 4);
    {
        std::lock_guard<std::mutex> lk(m);
        capture_pending = false;
        if (!rgba) return;
        ready.swap(incoming);
        ready_w = w, ready_h = h, ready_screen = screen;
        frame_ready = true;
    }
    wake.notify_one();
}

bool remote_pad(Pad &out) {
    std::lock_guard<std::mutex> lk(m);
    const auto now = Clock::now();
    if (!client_active || now - input_when > milliseconds(500)) return false;
    out = pad;
    // a touch or press that began here a moment ago stays, however soon it ended (MIN_TOUCH)
    if (!out.touching && now - touch_at < MIN_TOUCH) out.touching = true, out.tx = touch_x, out.ty = touch_y;
    for (int i = 0; i < 16; i++)
        if (now - press_at[i] < MIN_PRESS) out.buttons |= 1u << i;
    return true;
}

void set_amiibo_wanted(bool wanted) { amiibo_wanted = wanted; }

bool take_amiibo(RemoteAmiibo &out) {
    std::lock_guard<std::mutex> lk(m);
    if (!amiibo_pending) return false;
    out = amiibo_read;
    amiibo_pending = false;
    return true;
}

bool receiver_connected() {
    std::lock_guard<std::mutex> lk(m);
    return client_active;
}

int amiibo_write(bool create, uint32_t access_id, const uint8_t uid[7], const uint8_t *data, uint32_t size) {
    std::unique_lock<std::mutex> lk(m);
    if (!client_active || size > 0xD8) return -1;
    static u32 next_id;
    const u32 id = write_id = ++next_id;
    write_packet.assign(HEADER + 18 + size, 0);
    u8 *p = write_packet.data();
    head(p, 9);
    wr32(p + HEADER, id);
    p[HEADER + 4] = create ? 1 : 0;
    wr32(p + HEADER + 5, access_id);
    memcpy(p + HEADER + 9, uid, 7);
    wr16(p + HEADER + 16, (u16)size);
    memcpy(p + HEADER + 18, data, size);
    wake.notify_all();
    // (a figure takes a second or two to write; the receiver's first answer can be lost)
    const bool answered = write_cv.wait_for(lk, std::chrono::seconds(8), [id] { return write_done_id == id; });
    if (!answered && write_id == id) write_packet.clear();
    return answered ? write_result : -1;
}

bool take_menu_request() { return menu_request.exchange(false); }
int take_layout_request() { return layout_request.exchange(-1); }
int take_fps_request() { return fps_request.exchange(-1); }
void set_status(u32 fps, bool fps_counter, int layout) { game_fps = fps, fps_shown = fps_counter, host_layout = layout; }

void audio(const s16 *stereo, size_t frames) {
    if (!audio_on.load(std::memory_order_relaxed)) return;
    bool queued = false;
    {
        std::lock_guard<std::mutex> lk(audio_m);
        while (frames) {
            const size_t take = std::min(frames, AUDIO_FRAMES - audio_fill);
            memcpy(audio_part.data() + audio_fill * 2, stereo, take * 4);
            audio_fill += take, stereo += take * 2, frames -= take;
            if (audio_fill == AUDIO_FRAMES) {
                if (audio_q.size() >= 48) audio_q.pop_front();  // the receiver isn't keeping up: stay current
                audio_q.push_back(audio_part);
                audio_fill = 0;
                queued = true;
            }
        }
    }
    if (queued) {  // the sender sends it now, not at its next wake-up (sound late is heard as gaps)
        {
            std::lock_guard<std::mutex> lk(m);
            audio_wake = true;
        }
        wake.notify_one();
    }
}
}  // namespace share
