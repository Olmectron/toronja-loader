// APT: applet manager. Only the application slot exists; the home menu and the applets are absent (library applets
// run as HLE, system applets such as the browser close as soon as they start).
#include <atomic>
#include <chrono>
#include <deque>
#include <thread>

#include "../service.h"
#include "../amiibo.h"
#include "../swkbd.h"
#include "services.h"

namespace kernel {

namespace {
struct Parameter {
    u32 sender = 0, dest = 0x300, signal = 0;
    ObjPtr object;
    std::vector<u8> buffer;
};

struct AptState {
    std::shared_ptr<Mutex> lock = std::make_shared<Mutex>();
    std::shared_ptr<Event> notif = make_event(ONESHOT, "APT notification");
    std::shared_ptr<Event> param_ev = make_event(ONESHOT, "APT parameter");
    std::deque<Parameter> params;
    std::deque<u32> notifications;
    bool initialized = false;
    u32 cpu_limit = 0;
    u32 screencap = 0;
    std::shared_ptr<SharedMem> font;
    u32 lib_applet = 0;
};
AptState apt;
}  // namespace

static void send_parameter(Parameter p) {
    apt.params.push_back(std::move(p));
    apt.param_ev->signal();
}

// Library applets run as HLE: they answer the capture-buffer request and finish at once.
static void applet_receive(u32 id, u32 signal, u32 ptr, u32 size) {
    if (signal == 2) {  // Request: wants a shared memory block for the screen capture
        u32 cap = size >= 4 ? r32(ptr) : 0x1000;
        if (!cap) cap = 0x1000;
        static std::shared_ptr<SharedMem> capture;  // one block, reused by every launch (nothing reads it)
        if (!capture || capture->size < cap) {
            capture = std::make_shared<SharedMem>();
            capture->name = "applet capture";
            capture->size = cap;
            capture->backing = mem::hle_alloc(cap);
        }
        send_parameter({id, 0x300, 3, capture, {}});  // Response
    }
}

// System applets (the browser, ...) are absent: the one started takes the application's request at once and closes
static void system_applet_receive(u32 id, u32 signal) {
    if (signal != 16) return;  // RequestForSysApplet
    send_parameter({id, 0x300, 3, nullptr, {}});   // Response
    if (id == 0x119) {
        // amiibo Settings: a game starts it for a figure with no owner and nickname yet, and scans the figure again when it is back. The
        // host's own settings do that where there are some (amiibo::settings); the game is woken only when the player is done there.
        // Without them it is woken after a moment, not at once: a game puts its sound to sleep for the applet, and one woken before
        // that had finished lost its sound for good and then hung waiting for it (2026-12-09, after the second start).
        bool not_set_up = true;
        {
            amiibo::Figure f;
            uint32_t serial = 0;
            if (amiibo::poll(&f, &serial)) not_set_up = !f.registered;
        }
        std::thread([id, not_set_up] {
            const auto began = std::chrono::steady_clock::now();
            const bool ran = amiibo::settings(not_set_up);
            LOG("[apt] amiibo Settings: %s\n", ran ? "the console's own ran" : "none here, back to the game");
            std::this_thread::sleep_until(began + std::chrono::milliseconds(1500));
            Lock lk(kmutex);
            run_when_quiescent([id] { send_parameter({id, 0x300, 10, nullptr, {}}); });  // WakeupByExit
            schedule_async();
        }).detach();
        return;
    }
    send_parameter({id, 0x300, 10, nullptr, {}});  // WakeupByExit: back to the application
}

// The Mii selector returns the player's Mii (misc.cpp: the console account's, or a stand-in "Player")
static std::vector<u8> mii_selector_result() {
    std::vector<u8> r(0x84, 0);
    r[8] = r[9] = r[10] = r[11] = 0xFF;  // a Mii was selected (0), not a guest (0), guest index -1
    const auto mii = player_mii();
    memcpy(&r[0x0C], mii.data(), 0x60);
    return r;
}

// Software keyboard (SwkbdState, 0x400 bytes). The player types the text in the window (swkbd.h, drawn by
// menu.mm) and the applet finishes when they confirm or cancel; with RECOMP_SWKBD_TEXT it "types" that at once
// (tests). The text goes into the shared memory block the application passed, as UTF-16 at offset 0.
static std::string utf8(const std::u16string &s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        u32 c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (s[++i] - 0xDC00);
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) o += (char)(0xC0 | c >> 6), o += (char)(0x80 | (c & 0x3F));
        else if (c < 0x10000) o += (char)(0xE0 | c >> 12), o += (char)(0x80 | (c >> 6 & 0x3F)), o += (char)(0x80 | (c & 0x3F));
        else o += (char)(0xF0 | c >> 18), o += (char)(0x80 | (c >> 12 & 0x3F)), o += (char)(0x80 | (c >> 6 & 0x3F)), o += (char)(0x80 | (c & 0x3F));
    }
    return o;
}
static std::u16string utf16(const std::string &s) {
    std::u16string o;
    for (size_t i = 0; i < s.size();) {
        u8 b = (u8)s[i];
        int n = b < 0x80 ? 0 : b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : -1;
        if (n < 0 || i + n >= s.size() + (n ? 0 : 1)) {
            i++;
            continue;
        }
        u32 c = n == 0 ? b : b & (0x3F >> n);
        for (int k = 1; k <= n; k++) c = c << 6 | ((u8)s[i + k] & 0x3F);
        i += n + 1;
        if (c >= 0x10000) o += (char16_t)(0xD800 + ((c - 0x10000) >> 10)), o += (char16_t)(0xDC00 + ((c - 0x10000) & 0x3FF));
        else o += (char16_t)c;
    }
    return o;
}

namespace {
struct SwkbdPending {
    u32 id = 0;
    std::vector<u8> cfg;
    ObjPtr mem;
};
std::mutex swkbd_m;  // guards the request the window reads (the rest is under the kernel lock)
swkbd::Request swkbd_req;
bool swkbd_active = false;
SwkbdPending swkbd_wait;
unsigned swkbd_serial = 0;
}  // namespace

// fills in the text and the button pressed (ok: the confirm button, else the cancel one)
static void swkbd_result(std::vector<u8> &cfg, ObjPtr mem, std::u16string text, bool ok) {
    auto wr32 = [&](size_t o, u32 v) { v = le32(v); memcpy(&cfg[o], &v, 4); };
    u32 buttons, max_len = cfg[0x20] | cfg[0x21] << 8;
    memcpy(&buttons, &cfg[0x04], 4);
    buttons = le32(buttons) + 1;
    auto sm = std::dynamic_pointer_cast<SharedMem>(mem);
    if (max_len && text.size() > max_len) text.resize(max_len);
    if (sm && (text.size() + 1) * 2 <= sm->size) {
        for (size_t i = 0; i < text.size(); i++) w16(sm->backing + 2 * (u32)i, text[i]);
        w16(sm->backing + 2 * (u32)text.size(), 0);
    }
    // D0_CLICK / D1_CLICK0, D1_CLICK1 / D2_CLICK0, D2_CLICK2: the left button cancels, the right one confirms
    wr32(0x138, buttons >= 3 ? (ok ? 5 : 3) : buttons == 2 ? (ok ? 2 : 1) : 0);
    wr32(0x144, 0);  // text_offset
    cfg[0x148] = (u8)text.size();
    cfg[0x149] = (u8)(text.size() >> 8);
    wr32(0x14C, 0);  // callback_result: OK
    LOG("[apt] software keyboard: %s \"%s\"\n", ok ? "typed" : "cancelled", utf8(text).c_str());
}

// true if the applet finished (else it waits for the player: swkbd::finish)
static bool swkbd_run(u32 id, std::vector<u8> &cfg, ObjPtr mem) {
    if (cfg.size() < 0x14C) return true;
    auto rd32 = [&](size_t o) { u32 v; memcpy(&v, &cfg[o], 4); return le32(v); };
    auto rd16s = [&](size_t o, size_t n) {
        std::u16string s;
        for (size_t i = 0; i < n; i++) {
            char16_t c = (char16_t)(cfg[o + 2 * i] | cfg[o + 2 * i + 1] << 8);
            if (!c) break;
            s += c;
        }
        return s;
    };
    auto sm = std::dynamic_pointer_cast<SharedMem>(mem);
    const u32 type = rd32(0x00), buttons = rd32(0x04) + 1, filters = rd32(0x18);
    std::u16string initial;
    if (sm && (s32)rd32(0x120) >= 0 && rd32(0x120) + 2 <= sm->size)
        for (u32 a = sm->backing + rd32(0x120); a + 2 <= sm->backing + sm->size && r16(a); a += 2) initial += (char16_t)r16(a);
    if (const char *t = getenv("RECOMP_SWKBD_TEXT")) {
        std::u16string text = *t ? utf16(t) : initial;
        if (text.empty()) text = type == 2 ? u"1" : u"Player";
        swkbd_result(cfg, mem, text, true);
        return true;
    }
    swkbd::Request r;
    r.hint = utf8(rd16s(0x90, 65));
    r.initial = utf8(initial);
    r.ok = utf8(rd16s(0x26 + 34 * (std::min(buttons, 3u) - 1), 17));
    r.cancel = buttons > 1 ? utf8(rd16s(0x26, 17)) : "";
    r.can_cancel = buttons > 1;
    r.max_len = cfg[0x20] | cfg[0x21] << 8;
    r.max_digits = cfg[0x24] | cfg[0x25] << 8;
    r.numpad = type == 2;
    r.password = rd32(0x0C) != 0;
    r.multiline = cfg[0x113] != 0;
    r.valid = (int)rd32(0x08);
    r.digits_limited = filters & 1;
    r.no_at = filters & 2;
    r.no_percent = filters & 4;
    r.no_backslash = filters & 8;
    LOG("[apt] software keyboard: waiting for the player (hint \"%s\", max %d)\n", r.hint.c_str(), r.max_len);
    swkbd_wait = {id, cfg, mem};
    std::lock_guard<std::mutex> g(swkbd_m);
    r.serial = ++swkbd_serial;
    swkbd_req = r;
    swkbd_active = true;
    return false;
}

static void applet_run(u32 id, std::vector<u8> buf, ObjPtr mem = nullptr) {
    u32 kind = id & 0xFF;
    if (kind == 0x02) {
        LOG("[apt] Mii selector: returning the standard Mii\n");
        send_parameter({id, 0x300, 10, nullptr, mii_selector_result()});
        return;
    }
    if (kind == 0x06 && buf.size() >= 8) {
        // error/EULA applet: return code 0 (success). ErrEulaConfig.return_code is at offset 0xF0C? keep the
        // buffer and clear the result fields the caller checks
        LOG("[apt] error applet: type %u code %08x\n", buf[0], *(u32 *)&buf[4]);
    } else if (kind == 0x01) {
        if (!swkbd_run(id, buf, mem)) return;
    } else {
        LOG("[apt] library applet %x: finishing immediately\n", id);
    }
    send_parameter({id, 0x300, 10, nullptr, std::move(buf)});  // WakeupByExit
}

}  // namespace kernel

bool swkbd::pending(Request *out) {
    std::lock_guard<std::mutex> g(kernel::swkbd_m);
    if (kernel::swkbd_active && out) *out = kernel::swkbd_req;
    return kernel::swkbd_active;
}

void swkbd::finish(const std::string &text, bool ok) {
    using namespace kernel;
    Lock lk(kmutex);
    {
        std::lock_guard<std::mutex> g(swkbd_m);
        if (!swkbd_active) return;
        swkbd_active = false;
    }
    auto w = std::make_shared<SwkbdPending>(std::move(swkbd_wait));
    swkbd_wait = {};
    std::u16string t = utf16(text);
    run_when_quiescent([w, t, ok] {
        swkbd_result(w->cfg, w->mem, t, ok);
        send_parameter({w->id, 0x300, 10, nullptr, std::move(w->cfg)});  // WakeupByExit
    });
    schedule_async();
}

namespace kernel {

void apt_notify(u32 signal) {
    apt.notifications.push_back(signal);
    apt.notif->signal();
}

// The lid. Closed, a 3DS asks the game whether it may sleep (3); a game that accepts is told that it does (5) and waits until the lid
// is opened (6), and one that refuses goes on (music with the lid closed). Opened before it answered: the question is taken back (4).
// ptm's GetShellState tells the lid at any time, for a game that only looks at it. Nothing of ours stops meanwhile.
static std::atomic<bool> lid_is_closed{false};
static bool lid_asleep;  // (kmutex) the game accepted and was told
bool lid_closed() { return lid_is_closed; }
void lid_set(bool closed) {
    Lock lk(kmutex);
    if (closed == lid_is_closed) return;
    lid_is_closed = closed;
    if (closed) lid_asleep = false;
    if (apt.initialized) apt_notify(closed ? 3 : lid_asleep ? 6 : 4);
    if (!closed) lid_asleep = false;
    LOG("[apt] the lid: %s\n", closed ? "closed, the game is asked whether it sleeps" : "open");
    schedule_async();
}
static void lid_reply(u32 reply) {  // 0 no, 1 yes, 2 later (it answers again)
    LOG("[apt] sleep: the game answers %s\n", reply == 1 ? "yes" : reply == 2 ? "later" : "no");
    if (reply != 1 || !lid_is_closed || lid_asleep) return;
    lid_asleep = true;
    apt_notify(5);
}

struct AptService : Service {
    using Service::Service;
    void handle(IPC &ipc) override {
        switch (ipc.cmd()) {
        case 0x0001:  // GetLockHandle(attributes)
            ipc.ok(3, 2);
            ipc.set(2, ipc[1]);
            ipc.set(3, 0);
            ipc.handles(4, {apt.lock});
            break;
        case 0x0002:  // Initialize(app_id, attributes)
            ipc.ok(1, 3);
            set_handles(ipc);
            if (!apt.initialized) {
                apt.initialized = true;
                send_parameter({0, 0x300, 1, nullptr, {}});  // Wakeup
            }
            break;
        case 0x0003:  // Enable
        case 0x0004:  // Finalize
            ipc.ok();
            break;
        case 0x0005:  // GetAppletManInfo(pos)
            ipc.ok(5);
            ipc.set(2, 0);       // active applet pos: app
            ipc.set(3, 0);       // requested applet id
            ipc.set(4, 0x101);   // home menu
            ipc.set(5, 0x300);   // active: application
            break;
        case 0x0006: {  // GetAppletInfo(app_id)
            ipc.ok(7);
            ipc.set64(2, 0x0004003000008F02ull);
            ipc.set(4, 0);  // media type
            ipc.set(5, 1);  // registered
            ipc.set(6, 1);  // loaded
            ipc.set(7, 0);  // attributes
            break;
        }
        case 0x0009:  // IsRegistered(app_id)
            ipc.ok(2);
            ipc.set(2, ipc[1] == 0x300 || ipc[1] == 0x101 || (apt.lib_applet && ipc[1] == apt.lib_applet) ? 1 : 0);
            break;
        case 0x000B:  // InquireNotification
            ipc.ok(2);
            ipc.set(2, apt.notifications.empty() ? 0 : apt.notifications.front());
            if (!apt.notifications.empty()) apt.notifications.pop_front();
            break;
        case 0x000C: {  // SendParameter(src, dst, signal, size, handle, buffer)
            u32 dst = ipc[2], signal = ipc[3], size = ipc[4];
            LOG("[apt] SendParameter src=%x dst=%x signal=%x size=%x\n", ipc[1], dst, signal, size);
            if ((dst & 0xF00) == 0x200 || (dst & 0xF00) == 0x400) applet_receive(dst, signal, ipc[8], size);
            if ((dst & 0xF00) == 0x100) system_applet_receive(dst, signal);
            ipc.ok();
            break;
        }
        case 0x0016:  // PreloadLibraryApplet(id)
        case 0x0018:  // PrepareToStartLibraryApplet(id)
        case 0x0019:  // PrepareToStartSystemApplet(id)
            LOG("[apt] %s %s applet %x\n", ipc.cmd() == 0x16 ? "preload" : "prepare",
                ipc.cmd() == 0x19 ? "system" : "library", ipc[1]);
            apt.lib_applet = ipc[1];
            ipc.ok();
            break;
        case 0x0017:  // FinishPreloadingLibraryApplet
        case 0x0022:  // PrepareToCloseApplication(cancel preload)
        case 0x0027:  // CloseApplication(size, handle, buffer): ExitProcess follows
            ipc.ok();
            break;
        case 0x001E:    // StartLibraryApplet(id, size, handle, buffer)
        case 0x001F: {  // StartSystemApplet(id, size, handle, buffer): absent, see system_applet_receive
            u32 id = ipc[1], size = ipc[2], src = ipc[6];
            LOG("[apt] Start%sApplet %x size %x\n", ipc.cmd() == 0x1F ? "System" : "Library", id, size);
            std::vector<u8> buf(gptr(src), gptr(src) + size);
            if (ipc.cmd() == 0x1F && id == 0x119) {  // (its request isn't documented anywhere: kept in the log to learn it)
                std::string hex;
                char b[4];
                for (size_t i = 0; i < buf.size() && i < 0x60; i++) snprintf(b, sizeof b, "%02x%s", buf[i], (i & 3) == 3 ? " " : ""), hex += b;
                LOG("[apt] amiibo Settings request: %s\n", hex.c_str());
            }
            if (ipc.cmd() != 0x1F) applet_run(id, buf, get_object(ipc[4]));
            ipc.ok();
            break;
        }
        case 0x000D:    // ReceiveParameter(app_id, size)
        case 0x000E: {  // GlanceParameter
            if (apt.params.empty()) {
                ipc.result(0xC8A0CFEF);  // no data
                break;
            }
            Parameter p = apt.params.front();
            if (ipc.cmd() == 0x000D) {
                apt.params.pop_front();
                if (!apt.params.empty()) apt.param_ev->signal();  // one-shot: the next one waiting is told too
            }
            u32 max = ipc[2];
            u32 n = std::min<u32>(max, (u32)p.buffer.size());
            ipc.ok(4, 4);
            ipc.set(2, p.sender);
            ipc.set(3, p.signal);
            ipc.set(4, n);
            ipc.handles(5, {p.object}, true);
            u32 dst = ipc.static_buffer(0);
            if (n) memcpy(gptr(dst), p.buffer.data(), n);
            ipc.static_desc(7, 0, n);
            break;
        }
        case 0x000F:  // CancelParameter
            ipc.ok(2);
            ipc.set(2, 1);
            break;
        case 0x003E:  // ReplySleepQuery(app_id, reply)
            lid_reply(ipc[2]);
            ipc.ok();
            break;
        case 0x003F:  // ReplySleepNotificationComplete
        case 0x0040:  // SendCaptureBufferInfo
        case 0x0043:  // NotifyToWait
        case 0x003B:  // ReplySleepQuery
        case 0x003C:  // ReplySleepNotificationComplete
        case 0x0055:  // SetScreenCapPostPermission
            if (ipc.cmd() == 0x0055) apt.screencap = ipc[1];
            ipc.ok();
            break;
        case 0x0056:
            ipc.ok(2);
            ipc.set(2, apt.screencap);
            break;
        case 0x0044:  // GetSharedFont
            get_shared_font(ipc);
            break;
        case 0x004B: {  // AppletUtility(cmd, in_size, out_size, in static buffer)
            u32 out_size = ipc[3];
            u32 dst = ipc.static_buffer(0);
            if (out_size) memset(gptr(dst), 0, out_size);
            if (ipc[1] == 6 && out_size) w8(dst, 1);  // TryLockTransition: allowed
            ipc.ok(2, 2);
            ipc.set(2, 0);
            ipc.static_desc(3, 0, out_size);
            break;
        }
        case 0x004F:  // SetAppCpuTimeLimit
            apt.cpu_limit = ipc[2];
            ipc.ok();
            break;
        case 0x0050:
            ipc.ok(2);
            ipc.set(2, apt.cpu_limit);
            break;
        case 0x004D: {  // GetStartupArgument(size, type)
            u32 size = ipc[1];
            u32 dst = ipc.static_buffer(0);
            if (size) memset(gptr(dst), 0, std::min<u32>(size, 0x1000));
            ipc.ok(2, 2);
            ipc.set(2, 0);
            ipc.static_desc(3, 0, std::min<u32>(size, 0x1000));
            break;
        }
        case 0x0103:  // GetApplicationRunningMode: 2 a New 3DS program on a New 3DS (1 on an old one). One game reads the second stick
            // (through ir:USER, as a Circle Pad Pro) only when this says 2, whatever 0x0101 says (2026-12-10). With the option off the
            // answer stays the one every game was tested with.
            if (!new_3ds()) {
                unimplemented(ipc);
                break;
            }
            LOG("[apt] the game asks how it runs: as a New 3DS program\n");
            ipc.ok(2);
            ipc.set(2, 2);
            break;
        case 0x0101:  // GetTargetPlatform (libctru's CheckNew3DSApp)
        case 0x0102: {  // CheckNew3DS
            static bool said[2];
            if (!said[ipc.cmd() & 1]) {
                said[ipc.cmd() & 1] = true;
                LOG("[apt] the game asks whether this is a New 3DS (%s): %s\n", ipc.cmd() == 0x0101 ? "for this program" : "the console",
                    new_3ds() ? "yes" : "no (Advanced options > New 3DS says so)");
            }
            ipc.ok(2);
            ipc.set(2, new_3ds() ? 1 : 0);
            break;
        }
        case 0x0046:  // Wrap(out size, in size, nonce offset, nonce size, in buffer, out buffer)
        case 0x0047:  // Unwrap
            wrap(ipc, ipc.cmd() == 0x0046);
            break;
        default:
            unimplemented(ipc);
        }
    }
    // Wrap seals data with a console key (AES-CCM) for the game to keep, Unwrap opens it again (game M3 uses them). It never leaves
    // this console, so the seal here is the data itself and a 16-byte check: what Wrap made opens, anything else fails as on a 3DS.
    // Both keep the layouts: Wrap puts the nonce (taken from nonce offset) first and the check last; Unwrap puts the nonce back.
    static void wrap(IPC &ipc, bool seal) {
        const u32 out_size = ipc[1], in_size = ipc[2], nonce_at = ipc[3], nonce_size = std::min<u32>(ipc[4] & ~3u, 12), in = ipc[6], out = ipc[8];
        auto check = [](const std::vector<u8> &d, u8 *mac) {  // two 64-bit FNV-1a hashes, forwards and backwards
            u64 a = 0xcbf29ce484222325ull, b = 0x84222325cbf29ce4ull;
            for (size_t i = 0; i < d.size(); i++) a = (a ^ d[i]) * 0x100000001b3ull, b = (b ^ d[d.size() - 1 - i]) * 0x100000001b3ull;
            for (int i = 0; i < 8; i++) mac[i] = (u8)(a >> 8 * i), mac[8 + i] = (u8)(b >> 8 * i);
        };
        std::vector<u8> src(in_size), body;  // body: the nonce, then the data without it
        for (u32 i = 0; i < in_size; i++) src[i] = r8(in + i);
        u32 res = 0;
        if (seal && nonce_at + nonce_size <= in_size) {
            body.assign(src.begin() + nonce_at, src.begin() + nonce_at + nonce_size);
            body.insert(body.end(), src.begin(), src.begin() + nonce_at);
            body.insert(body.end(), src.begin() + nonce_at + nonce_size, src.end());
            u8 mac[16];
            check(body, mac);
            body.insert(body.end(), mac, mac + 16);
        } else if (!seal && in_size >= nonce_size + 16 && nonce_at <= in_size - nonce_size - 16) {
            std::vector<u8> sealed(src.begin(), src.end() - 16);
            u8 mac[16];
            check(sealed, mac);
            if (memcmp(mac, &src[in_size - 16], 16)) {
                res = 0xC9010401;  // PS, wrong argument: what a 3DS answers when the check fails
            } else {
                body.assign(sealed.begin() + nonce_size, sealed.begin() + nonce_size + nonce_at);
                body.insert(body.end(), sealed.begin(), sealed.begin() + nonce_size);
                body.insert(body.end(), sealed.begin() + nonce_size + nonce_at, sealed.end());
            }
        } else {
            res = 0xC9010401;
        }
        for (u32 i = 0; i < out_size && i < body.size(); i++) w8(out + i, body[i]);
        ipc.result(res, 1, 4);
        ipc.set(2, (in_size << 4) | 0xA);
        ipc.set(3, in);
        ipc.set(4, (out_size << 4) | 0xC);
        ipc.set(5, out);
    }
    void set_handles(IPC &ipc) {
        ipc.set(2, 1 << 26);  // copy 2 handles
        ipc.set(3, add_handle(apt.notif));
        ipc.set(4, add_handle(apt.param_ev));
    }
    void get_shared_font(IPC &ipc) {
        if (!apt.font) {
            apt.font = load_shared_font();
        }
        if (!apt.font) {
            LOG("[apt] GetSharedFont: no shared font available\n");
            g_missing_shared_font = true;
            ipc.result(0xC8A0CFEF);
            return;
        }
        ipc.ok(2, 2);
        ipc.set(2, apt.font->backing);
        ipc.handles(3, {apt.font});
    }
};

void register_apt() {
    register_service(std::make_shared<AptService>("APT:U"));
    register_service(std::make_shared<AptService>("APT:A"));
    register_service(std::make_shared<AptService>("APT:S"));
}

}  // namespace kernel
