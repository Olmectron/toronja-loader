// The amiibo reader for nfc:u (amiibo.h): the console's own, in the right Joy-Con or a Pro Controller, through nfp. Turned on only while
// the game scans; a thread of its own talks to it, so neither the frontend nor the kernel lock ever waits on the hardware. nfp hands the
// figure over decrypted, so no amiibo keys are needed: nfp:dbg's GetAll gives all of it at once, app data and owner Mii included (in the
// 3DS's own Mii format), and nfp:user, if dbg is refused, the parts a game sees, the app data then opened when the game opens it.
//
// Any failure (NFC off, no controller with a reader, the service refused, a tag that isn't an amiibo, a figure taken off mid-read) is no
// figure, or an error result for the call that met it: nothing here waits for long, and the reader is tried again while the game scans.
#include <switch.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <thread>

#include "amiibo.h"
#include "rt.h"
#include "share_switch.h"

namespace {

static_assert(offsetof(NfpData, mii_v3_crc16) - offsetof(NfpData, mii_v3) == 0x5E, "a 3DS Mii is 0x5E bytes and its CRC");

constexpr s32 MAX_DEVICES = 4;
constexpr auto POLL = std::chrono::milliseconds(50);
constexpr auto GRACE = std::chrono::milliseconds(400);  // scanning stopped this long before the reader is let go
constexpr auto RETRY = std::chrono::seconds(1);  // the reader again after it couldn't be had (a controller may be connected meanwhile)

// The figure as poll() hands it out: held only to copy it, as poll() is called with the kernel lock held.
std::mutex snap_mtx;
amiibo::Figure snap;
bool snap_present = false;
uint32_t snap_serial = 0, last_serial = 0;
std::atomic<bool> last_set_up{false};  // the last figure read had its owner and nickname (it is gone from the snapshot once the reader is off)

// One caller of nfp at a time: the reader thread, or an app area call from the game's thread.
std::mutex nfp_mtx;
std::atomic<bool> session{false};  // (read by the thread under ctl_mtx too)
bool debug = false;
s32 ndev = 0;
NfcDeviceHandle dev[MAX_DEVICES];
bool bad[MAX_DEVICES];   // a tag that won't mount as an amiibo, left alone until it's taken off
int mounted = -1;        // the device with the figure on it
uint32_t mounted_serial = 0;
bool app_open = false;   // nfp's app area opened for this access id
uint32_t app_id = 0;
std::chrono::steady_clock::time_point retry_at;
std::atomic<bool> told_no_reader{false};  // logged once each time the game starts scanning
bool told_detect = false;     // a StartDetection failure, logged once a session
// A figure on the reader of the console this one's screen is shared with (Toronja Link, share_switch.cpp): it read it and sent
// it whole, so the game is answered from the snapshot, and what the game writes goes back to that console to be written there.
std::atomic<uint32_t> remote_serial{0};  // the snapshot's serial while it is that figure; 0 otherwise
uint8_t remote_uid[7];

// What the thread is asked to do
std::mutex ctl_mtx;
std::condition_variable ctl_cv;
bool want = false, quit = false;

void log_rc(const char *what, Result rc) { LOG("[nfc] %s failed (%04u-%04u)\n", what, 2000 + R_MODULE(rc), R_DESCRIPTION(rc)); }

// nfp's results in the 3DS's terms (module 115, as Atmosphere's and yuzu's tables number them)
amiibo::Result map_rc(Result rc) {
    if (R_MODULE(rc) == 115) switch (R_DESCRIPTION(rc)) {
        case 128: return amiibo::NEED_CREATE;          // application area not initialized
        case 152: return amiibo::ACCESS_ID_MISMATCH;   // another access id's
        case 168: return amiibo::ALREADY_CREATED;      // application area exists
        case 64: case 73: case 97: return amiibo::GONE;  // no device, wrong state, tag removed
        }
    return amiibo::IO_ERROR;
}

void publish(const amiibo::Figure *f) {
    std::lock_guard<std::mutex> l(snap_mtx);
    if (f) {
        snap = *f;
        last_set_up = f->registered;
        if (++last_serial == 0) last_serial = 1;
        snap_serial = last_serial;
        snap_present = true;
    } else {
        snap_present = false;
        snap_serial = 0;
    }
}

void utf8_to_16(const char *s, uint16_t *out, int n) {
    int k = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p && k < n - 1;) {
        uint32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        for (; more && (*p & 0xC0) == 0x80; more--) c = c << 6 | (*p++ & 0x3F);
        if (c > 0xFFFF) c = '?';  // (no amiibo name needs a surrogate pair)
        out[k++] = (uint16_t)c;
    }
    out[k] = 0;
}

// What nfp:dbg's GetAll gives, in the figure's terms
void from_all(const NfpData &all, amiibo::Figure &f) {
    f.version = (u8)all.version;
    f.write_year = all.last_write_date.year;
    f.write_month = all.last_write_date.month;
    f.write_day = all.last_write_date.day;
    f.write_counter = all.write_counter;
    f.registered = (all.flags & NfpAmiiboFlag_Valid) != 0;
    if (f.registered) {
        memcpy(f.mii, &all.mii_v3, sizeof f.mii);
        for (int i = 0; i < 10; i++) f.name[i] = all.amiibo_name[i];
        f.font_region = all.font_region;
        f.setup_year = all.first_write_date.year;
        f.setup_month = all.first_write_date.month;
        f.setup_day = all.first_write_date.day;
    }
    f.app_area_known = true;
    f.app_area_exists = (all.flags & NfpAmiiboFlag_ApplicationAreaExists) != 0;
    if (f.app_area_exists) {
        f.access_id = all.access_id;
        memcpy(f.app_area, all.application_area, sizeof f.app_area);
    }
}

// (nfp_mtx held) The mounted figure, all of it the game may ask about.
bool read_figure(const NfcDeviceHandle &d, amiibo::Figure &f) {
    NfpTagInfo ti{};
    Result rc = nfpGetTagInfo(&d, &ti);
    if (R_FAILED(rc)) return log_rc("GetTagInfo", rc), false;
    f.uid_len = std::min<u8>(ti.uid.uid_length, sizeof f.uid);
    memcpy(f.uid, ti.uid.uid, f.uid_len);
    NfpModelInfo mi{};
    rc = nfpGetModelInfo(&d, &mi);
    if (R_FAILED(rc)) return log_rc("GetModelInfo", rc), false;
    memcpy(f.character, mi.character_id, 3);
    f.series = mi.series_id;
    f.model_number = mi.numbering_id;
    f.type = mi.nfp_type;

    if (debug) {
        static NfpData all;  // (0x298 bytes; nfp_mtx held)
        memset(&all, 0, sizeof all);
        rc = nfpGetAll(&d, &all);
        if (R_SUCCEEDED(rc)) {
            from_all(all, f);
            return true;
        }
        log_rc("GetAll", rc);  // then as nfp:user would
    }
    NfpCommonInfo ci{};
    if (R_SUCCEEDED(nfpGetCommonInfo(&d, &ci))) {
        f.version = (u8)ci.version;
        f.write_year = ci.last_write_date.year;
        f.write_month = ci.last_write_date.month;
        f.write_day = ci.last_write_date.day;
        f.write_counter = ci.write_counter;
    }
    static NfpRegisterInfo ri;
    memset(&ri, 0, sizeof ri);
    if (R_SUCCEEDED(nfpGetRegisterInfo(&d, &ri))) {  // (fails for a figure never set up)
        f.registered = true;  // the owner's Mii is the Switch's format here: left empty
        utf8_to_16(ri.amiibo_name, f.name, 11);
        f.font_region = ri.font_region;
        f.setup_year = ri.first_write_date.year;
        f.setup_month = ri.first_write_date.month;
        f.setup_day = ri.first_write_date.day;
    }
    return true;
}

void restart_detection(int i) {
    nfpStopDetection(&dev[i]);
    Result rc = nfpStartDetection(&dev[i]);
    if (R_FAILED(rc) && !told_detect) log_rc("StartDetection", rc);  // (tried again every look: logged once)
    told_detect = told_detect || R_FAILED(rc);
}

// (nfp_mtx held) The reader off: the figure let go, detection stopped, the service closed, so the controller's NFC is off too.
void close_session(bool logged = true) {
    if (!session) return;
    publish(nullptr);  // (first: the game must not be shown a figure that is being let go)
    if (mounted >= 0) nfpUnmount(&dev[mounted]);
    for (s32 i = 0; i < ndev; i++) nfpStopDetection(&dev[i]);
    nfpExit();
    session = false;
    mounted = -1;
    app_open = false;
    ndev = 0;
    publish(nullptr);
    if (logged) LOG("[nfc] reader off\n");
}

// (nfp_mtx held)
bool open_session() {
    if (session) return true;
    if (std::chrono::steady_clock::now() < retry_at) return false;
    retry_at = std::chrono::steady_clock::now() + RETRY;
    Result rc = nfpInitialize(NfpServiceType_Debug);
    debug = R_SUCCEEDED(rc);
    if (!debug) {
        Result rc2 = nfpInitialize(NfpServiceType_User);
        if (R_FAILED(rc2)) {
            if (!told_no_reader) log_rc("nfp:dbg", rc), log_rc("nfp:user", rc2);
            told_no_reader = true;
            return false;
        }
    }
    ndev = 0;
    rc = nfpListDevices(&ndev, dev, MAX_DEVICES);
    if (R_FAILED(rc) || ndev <= 0) {
        if (!told_no_reader) {
            bool on = false;
            if (R_SUCCEEDED(nfcInitialize(NfcServiceType_User))) {
                nfcIsNfcEnabled(&on);
                nfcExit();
            }
            LOG("[nfc] no reader: %s\n", !on ? "NFC is off (airplane mode)" : "no controller with one (the right Joy-Con or a Pro Controller)");
        }
        told_no_reader = true;
        nfpExit();
        ndev = 0;
        return false;
    }
    ndev = std::min(ndev, MAX_DEVICES);
    told_detect = false;
    for (s32 i = 0; i < ndev; i++) {
        bad[i] = false;
        rc = nfpStartDetection(&dev[i]);
        if (R_FAILED(rc)) log_rc("StartDetection", rc);
    }
    session = true;
    mounted = -1;
    app_open = false;
    told_no_reader = false;
    LOG("[nfc] reader on: %d device(s), nfp:%s\n", (int)ndev, debug ? "dbg" : "user");
    return true;
}

// (nfp_mtx held) One look at the reader: a figure put on is mounted and read, the one mounted is checked for still being there.
void step() {
    if (!open_session()) return;
    if (mounted >= 0) {
        NfpDeviceState st = NfpDeviceState_Unavailable;
        Result rc = nfpGetDeviceState(&dev[mounted], &st);
        if (R_SUCCEEDED(rc) && (st == NfpDeviceState_TagMounted || st == NfpDeviceState_TagFound)) return;
        LOG("[nfc] figure taken off\n");
        nfpUnmount(&dev[mounted]);
        int i = mounted;
        mounted = -1;
        app_open = false;
        publish(nullptr);
        if (R_FAILED(rc)) return close_session();  // the controller went away: the reader is had again from the start
        restart_detection(i);
        return;
    }
    int failed = 0;
    for (s32 i = 0; i < ndev; i++) {
        NfpDeviceState st = NfpDeviceState_Unavailable;
        if (R_FAILED(nfpGetDeviceState(&dev[i], &st))) {
            failed++;
            continue;
        }
        if (st == NfpDeviceState_TagRemoved || (st == NfpDeviceState_Initialized)) {  // taken off, or detection stopped: look again
            bad[i] = false;
            restart_detection(i);
        } else if (st == NfpDeviceState_TagFound && !bad[i]) {
            Result rc = nfpMount(&dev[i], NfpDeviceType_Amiibo, NfpMountTarget_All);
            if (R_FAILED(rc)) {
                log_rc("Mount (not an amiibo, or a damaged one; left alone until it's taken off)", rc);
                bad[i] = true;
                continue;
            }
            amiibo::Figure f;
            if (!read_figure(dev[i], f)) {
                nfpUnmount(&dev[i]);
                bad[i] = true;
                continue;
            }
            mounted = i;
            app_open = false;
            remote_serial = 0;
            publish(&f);
            {
                std::lock_guard<std::mutex> l(snap_mtx);
                mounted_serial = snap_serial;
            }
            LOG("[nfc] figure read: %u-byte UID, %s\n", f.uid_len,
                f.app_area_known ? (f.app_area_exists ? "app data present" : "no app data") : "app data unread");
            return;
        }
    }
    if (failed && failed == ndev) close_session();  // every controller gone (disconnected, or the console slept)
}

// (nfp_mtx held) A figure the receiver read, if it sent one: it is the one on the reader unless this console's own has one
void remote_step() {
    static share::RemoteAmiibo r;
    if (!share::take_amiibo(r)) return;
    if (mounted >= 0) return;
    if (remote_serial && !memcmp(remote_uid, r.uid, 7)) return;  // (it sends a figure three times, against loss)
    static NfpData all;
    static_assert(sizeof all == sizeof r.nfp, "libnx's NfpData is what the receiver sends");
    memcpy(&all, r.nfp, sizeof all);
    amiibo::Figure f;
    f.uid_len = 7;
    memcpy(f.uid, r.uid, 7);
    f.character[0] = (u8)r.character, f.character[1] = (u8)(r.character >> 8), f.character[2] = r.variant;
    f.series = r.series;
    f.model_number = r.model;
    f.type = r.type;
    from_all(all, f);
    publish(&f);
    memcpy(remote_uid, r.uid, 7);
    {
        std::lock_guard<std::mutex> l(snap_mtx);
        remote_serial = snap_serial;
    }
    LOG("[nfc] figure read on the other console's reader: %s\n", f.app_area_exists ? "app data present" : "no app data");
}

// (nfp_mtx held) The game stopped looking: the other console's figure is off, as this console's own is
void remote_off() {
    if (!remote_serial) return;
    remote_serial = 0;
    publish(nullptr);
}

// The figure `serial` is the other console's
bool is_remote(uint32_t serial) { return serial != 0 && serial == remote_serial; }

amiibo::Result remote_result(int r) {
    switch (r) {
    case 0: return amiibo::OK;
    case 1: return amiibo::GONE;
    case 3: return amiibo::ACCESS_ID_MISMATCH;
    case 4: return amiibo::NEED_CREATE;
    case 5: return amiibo::ALREADY_CREATED;
    }
    if (r < 0) LOG("[nfc] the other console didn't answer the write (an older Toronja Link can't write a figure)\n");
    return amiibo::IO_ERROR;
}

struct Reader {
    std::thread t;
    void run() {
        for (;;) {
            bool on;
            {
                std::unique_lock<std::mutex> l(ctl_mtx);
                ctl_cv.wait(l, [] { return quit || want || session; });
                if (quit) break;
                // The reader is let go only when the game has stayed out of scanning for a moment. A game that saves to a figure stops
                // scanning and starts again at once, then writes: the reader closed in between took the figure with it, the game still
                // saw the one read before, and its write failed at once however long the figure was held (2026-12-09).
                if (!want && session) ctl_cv.wait_for(l, GRACE, [] { return quit || want; });
                if (quit) break;
                on = want;
            }
            {
                std::lock_guard<std::mutex> l(nfp_mtx);
                if (on) remote_step(), step();
                else remote_off(), close_session();
            }
            std::unique_lock<std::mutex> l(ctl_mtx);
            ctl_cv.wait_for(l, session || !on ? POLL : RETRY, [on] { return quit || want != on; });
            if (quit) break;
        }
        std::lock_guard<std::mutex> l(nfp_mtx);
        close_session(false);  // (at exit: the log may be gone)
    }
    void start() {  // (ctl_mtx held)
        if (t.joinable()) return;
        try {
            t = std::thread([this] { run(); });
        } catch (...) {
            LOG("[nfc] no thread for the reader: no figures this run\n");
        }
    }
    ~Reader() {  // at exit: the reader let go
        {
            std::lock_guard<std::mutex> l(ctl_mtx);
            quit = true;
        }
        ctl_cv.notify_all();
        if (t.joinable()) t.join();
    }
} reader;  // (after everything it uses, so it's gone first at exit)

// (nfp_mtx held) The figure `serial` is the one mounted
bool current(uint32_t serial) { return session && mounted >= 0 && serial != 0 && serial == mounted_serial; }

// (nfp_mtx held) The figure's app area as the game now has it, for the next time poll() is read
void update_snapshot(uint32_t serial, uint32_t id, const uint8_t *data, uint32_t size) {
    std::lock_guard<std::mutex> l(snap_mtx);
    if (snap_serial != serial) return;
    snap.app_area_known = snap.app_area_exists = true;
    snap.access_id = id;
    memset(snap.app_area, 0, sizeof snap.app_area);
    memcpy(snap.app_area, data, std::min<uint32_t>(size, sizeof snap.app_area));
}

}  // namespace

namespace amiibo {

void scan(bool on) {
    share::set_amiibo_wanted(on);
    {
        std::lock_guard<std::mutex> l(ctl_mtx);
        if (on && !want) told_no_reader = false;
        want = on;
        if (on) reader.start();
    }
    ctl_cv.notify_all();
}

// The console's own amiibo settings (the cabinet applet), for the owner and nickname of a figure that has none: the player holds
// the figure to the reader again there. Only that one of its four modes is ever started: the others erase what is on the figure.
bool settings(bool figure_not_set_up) {
    if (!figure_not_set_up || last_set_up) {
        LOG("[nfc] amiibo Settings asked for a figure already set up: not started (only owner and nickname are done here)\n");
        return false;
    }
    const AppletType at = appletGetAppletType();
    if (at != AppletType_Application && at != AppletType_SystemApplication) {
        LOG("[nfc] amiibo Settings needs the game opened in application mode\n");
        return false;
    }
    std::lock_guard<std::mutex> l(nfp_mtx);  // (the reader is the applet's meanwhile)
    remote_off();
    close_session();
    NfpLaAmiiboSettingsStartParam param{};
    NfpTagInfo tag{};
    NfcDeviceHandle handle{};
    bool has_info = false;
    static NfpRegisterInfo info;
    memset(&info, 0, sizeof info);
    LOG("[nfc] the console's amiibo settings: owner and nickname\n");
    ::Result rc = nfpLaStartNicknameAndOwnerSettings(&param, nullptr, nullptr, &tag, &handle, &has_info, &info);
    if (R_FAILED(rc)) {
        log_rc("the console's amiibo settings", rc);
        return false;
    }
    LOG("[nfc] the console's amiibo settings: %s\n", has_info ? "the figure has its owner and nickname now" : "left without setting the figure up");
    return true;
}

bool poll(Figure *out, uint32_t *serial) {
    std::lock_guard<std::mutex> l(snap_mtx);
    *serial = snap_present ? snap_serial : 0;
    if (snap_present) *out = snap;
    return snap_present;
}

Result open_app_area(uint32_t serial, uint32_t access_id, uint8_t *out) {
    if (is_remote(serial)) {  // (read whole by the other console: answered from what it sent)
        std::lock_guard<std::mutex> l(snap_mtx);
        if (snap_serial != serial) return GONE;
        if (!snap.app_area_exists) return NEED_CREATE;
        if (snap.access_id != access_id) return ACCESS_ID_MISMATCH;
        memcpy(out, snap.app_area, APP_AREA_SIZE);
        return OK;
    }
    std::lock_guard<std::mutex> l(nfp_mtx);
    if (!current(serial)) return GONE;
    ::Result rc = nfpOpenApplicationArea(&dev[mounted], access_id);
    if (R_FAILED(rc)) return log_rc("OpenApplicationArea", rc), map_rc(rc);
    app_open = true;
    app_id = access_id;
    u32 size = 0;
    memset(out, 0, APP_AREA_SIZE);
    rc = nfpGetApplicationArea(&dev[mounted], out, APP_AREA_SIZE, &size);
    if (R_FAILED(rc)) return log_rc("GetApplicationArea", rc), map_rc(rc);
    update_snapshot(serial, access_id, out, APP_AREA_SIZE);
    return OK;
}

Result write_app_area(uint32_t serial, uint32_t access_id, const uint8_t *data, uint32_t size) {
    if (is_remote(serial)) {
        size = std::min(size, APP_AREA_SIZE);
        const Result r = remote_result(share::amiibo_write(false, access_id, remote_uid, data, size));
        if (r == OK) update_snapshot(serial, access_id, data, size);
        return r;
    }
    std::lock_guard<std::mutex> l(nfp_mtx);
    if (!current(serial)) return GONE;
    size = std::min(size, APP_AREA_SIZE);
    ::Result rc;
    if (!app_open || app_id != access_id) {
        rc = nfpOpenApplicationArea(&dev[mounted], access_id);
        if (R_FAILED(rc)) return log_rc("OpenApplicationArea", rc), map_rc(rc);
        app_open = true;
        app_id = access_id;
    }
    rc = nfpSetApplicationArea(&dev[mounted], data, size);
    if (R_FAILED(rc)) {
        app_open = false;
        return log_rc("SetApplicationArea", rc), map_rc(rc);
    }
    rc = nfpFlush(&dev[mounted]);
    if (R_FAILED(rc)) return log_rc("Flush", rc), map_rc(rc);
    update_snapshot(serial, access_id, data, size);
    return OK;
}

Result create_app_area(uint32_t serial, uint32_t access_id, const uint8_t *data, uint32_t size) {
    if (is_remote(serial)) {
        size = std::min(size, APP_AREA_SIZE);
        const Result r = remote_result(share::amiibo_write(true, access_id, remote_uid, data, size));
        if (r == OK) update_snapshot(serial, access_id, data, size);
        return r;
    }
    std::lock_guard<std::mutex> l(nfp_mtx);
    if (!current(serial)) return GONE;
    size = std::min(size, APP_AREA_SIZE);
    ::Result rc = nfpCreateApplicationArea(&dev[mounted], access_id, data, size);
    if (R_FAILED(rc)) return log_rc("CreateApplicationArea", rc), map_rc(rc);
    rc = nfpFlush(&dev[mounted]);  // (Create writes the figure itself; this makes sure of it)
    if (R_FAILED(rc)) return log_rc("Flush", rc), map_rc(rc);
    app_open = false;
    update_snapshot(serial, access_id, data, size);
    return OK;
}

}  // namespace amiibo
