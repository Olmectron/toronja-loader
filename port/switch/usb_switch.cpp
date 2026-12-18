// SPDX-License-Identifier: GPL-2.0-or-later
// A USB drive's files as "usb:/...", read only, for the C library's calls (fopen, open, stat, opendir): what the rest of the program
// reads games with. On the Switch 2 over usb/ (its own reader of usb:hs), on the Switch 1 over libusbhsfs. After nx2-flow's
// usb_switch.cpp and usb_switch1.cpp, with their care:
// - the drive is only read, and only taken when the player asks for something of it;
// - usb:hs gives one session: it is let go before this program ends, and "in use" (0x615) is said in words;
// - the form of a read (Switch 2) is the fastest measured, and 4 KiB x 4, the one known to work, when a larger one fails;
// - a drive taken out in a game: the read waits for it and goes on where it was, if the same file is there again.
// A file may be cut for FAT32: a folder of its name with parts 00, 01, ..., or Game.3ds.001, .002, ... Both are shown as the one file.
#ifdef RECOMP_UNIVERSAL
#include "usb_switch.h"

#include <errno.h>
#include <fcntl.h>
#include <strings.h>
#include <switch.h>
#include <sys/iosupport.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <vector>

#include "rt.h"
#ifdef __SWITCH2__
#include "usb/usbms.h"
#else
#include <dirent.h>
#include <unistd.h>
#include "usbhsfs.h"
#endif

namespace usb {
namespace {

struct Entry {
    std::string name;
    bool dir;
    u64 size;
};

std::recursive_mutex lock;  // everything here, the drive's calls among it
std::atomic<bool> mounted{false}, waits{false}, playing{false}, quitting{false};
u32 taking = 0;             // one more each time a drive is taken: what was open before isn't any more
std::string described;

bool parts_name(const std::string &n) {  // a game's kind of file
    for (const char *e : {".3ds", ".cci", ".cia", ".cxi"})
        if (n.size() > 4 && !strcasecmp(n.c_str() + n.size() - 4, e)) return true;
    return false;
}

// ------------------------------------------------------------ the drive, one way on each console
#ifdef __SWITCH2__
using Image = UsbmsImage;
Result session_rc;
u32 form_size = 0x1000, form_count = 4;

Result open_session(Service *out) { return session_rc = smGetService(out, "usb:hs"); }
void say(const char *line) { LOG("[usb] %s\n", line); }

// MB/s of 8 MB from the partition's start, in the form set; under 0: a read failed
double measure() {
    const UsbmsInfo *const i = usbms_info();
    if (!i->block_size) return -1;
    const u32 piece = 0x40000, blocks = piece / i->block_size;
    std::vector<u8> b(piece);
    u32 at = i->partition_lba;
    const u64 began = armGetSystemTick();
    for (u32 done = 0; done < 8u << 20; done += piece, at += blocks)
        if ((u64)at + blocks > i->block_count || usbms_read_blocks(at, blocks, b.data())) return -1;
    const u64 ns = armTicksToNs(armGetSystemTick() - began);
    return ns ? (8u << 20) * 1e3 / (double)ns : 0;
}

bool take_drive(std::string &why, bool again) {
    const auto failed = [&](int attach) {
        why = session_rc == 0x615 ? "it is in use by another program. Close this one from HOME and open it again; if that doesn't help, restart the console"
              : attach == USBMS_NO_DRIVE ? "no USB drive answered (is it plugged in?)" : usbms_error();
        if (why.empty()) why = "no USB drive answered";
        usbms_close();
        return false;
    };
    session_rc = 0;
    if (usbms_open(open_session, say, again ? 2000 : 3000)) return failed(0);
    int attach = usbms_attach(again ? form_size : 0x10000, 4);
    if (attach || usbms_mount()) return failed(attach);
    if (again) return true;
    form_size = 0x1000, form_count = 4;
    double best = 0;
    bool bad = false;
    for (const u32 size : {0x1000u, 0x4000u, 0x10000u}) {
        if (usbms_set_transfer(size, 4)) break;
        const double mbs = measure();
        LOG("[usb] reads of 4 x %u KB: %.1f MB/s\n", size >> 10, mbs);
        if (mbs < 0) {
            bad = true;
            break;
        }
        if (mbs > best * 1.05) best = mbs, form_size = size;
    }
    if (bad) {  // (a failed transfer leaves the drive taking no more: from the start, in the form known to work)
        form_size = 0x1000;
        usbms_close();
        attach = 0;
        if (usbms_open(open_session, say, 3000) || (attach = usbms_attach(0x1000, 4)) || usbms_mount()) return failed(attach);
    } else {
        usbms_set_transfer(form_size, 4);
    }
    const UsbmsInfo *const i = usbms_info();
    char b[96];
    snprintf(b, sizeof b, "%.8s %.16s", i->vendor, i->product);
    described = b;
    while (!described.empty() && described.back() == ' ') described.pop_back();
    if (best > 0) snprintf(b, sizeof b, ", %.0f MB/s", best), described += b;
    return true;
}
void leave_drive() { usbms_close(); }

void each(const char *name, int dir, u64 size, void *to) { ((std::vector<Entry> *)to)->push_back({name, dir != 0, size}); }
bool list(const std::string &path, std::vector<Entry> &v) { return usbms_list(path.c_str(), each, &v) >= 0; }
Image *image_open(const std::string &path, u64 &size) { return usbms_image_open(path.c_str(), &size); }
bool image_read(Image *i, u64 at, void *to, size_t n) { return usbms_image_read(i, at, to, n) == 0; }
void image_close(Image *i) { usbms_image_close(i); }
bool answers() {  // (the drive in use, after a change of usb:hs's: another one put in beside it is none)
    const u32 n = usbms_info()->block_size;
    if (!n || n > 0x4000) return false;
    std::vector<u8> b(n);
    return usbms_read_blocks(0, 1, b.data()) == 0;
}
bool told_of_change() { return usbms_changed(); }

#else
struct Image {
    struct Part {
        int fd;
        u64 from, size;
    };
    std::vector<Part> parts;
    ~Image() {
        for (const Part &p : parts) ::close(p.fd);
    }
};
std::string drive;  // libusbhsfs's name for it, "ums0:"
bool started;

std::string first_drive() {
    UsbHsFsDevice d = {};
    if (!usbHsFsGetMountedDeviceCount() || usbHsFsListMountedDevices(&d, 1) != 1) return "";
    described = std::string(d.manufacturer) + " " + d.product_name;
    LOG("[usb] mounted as %s, file system %u\n", d.name, d.fs_type);
    return d.name;
}
bool take_drive(std::string &why, bool again) {
    if (!started) {
        const Result rc = usbHsFsInitialize(0);
        LOG("[usb] libusbhsfs: %x\n", rc);
        if (R_FAILED(rc)) {
            char b[96];
            snprintf(b, sizeof b, "USB drives can't be read on this console now (libusbhsfs: %x)", rc);
            return why = b, false;
        }
        started = true;
    }
    for (int k = 0; k < (again ? 5 : 30) && !usbHsFsGetMountedDeviceCount() && !quitting; k++) svcSleepThread(100000000);
    drive = first_drive();
    if (!drive.empty()) return true;
    why = usbHsFsGetPhysicalDeviceCount() ? "the USB drive has no FAT32 or exFAT partition that can be read" : "no USB drive answered (is it plugged in?)";
    return false;
}
void leave_drive() {
    drive.clear();
    if (started) usbHsFsExit();
    started = false;
}
bool list(const std::string &path, std::vector<Entry> &v) {
    if (drive.empty()) return false;
    const std::string at = drive + path;
    DIR *const d = opendir(at.c_str());
    if (!d) return false;
    while (const dirent *e = readdir(d)) {
        const std::string n = e->d_name;
        if (n == "." || n == "..") continue;
        struct stat st = {};
        if (::stat((at + (at.back() == '/' ? "" : "/") + n).c_str(), &st)) continue;
        v.push_back({n, S_ISDIR(st.st_mode), S_ISDIR(st.st_mode) ? 0 : (u64)st.st_size});
    }
    closedir(d);
    // Game.3ds.001 and on: told of once, as the one file
    std::vector<Entry> whole;
    for (const Entry &e : v) {
        const size_t n = e.name.size();
        const std::string head = n > 4 && e.name[n - 4] == '.' ? e.name.substr(0, n - 4) : "";
        if (e.dir || !parts_name(head) || e.name.find_first_not_of("0123456789", n - 3) != std::string::npos) continue;
        const auto it = std::find_if(whole.begin(), whole.end(), [&](const Entry &w) { return w.name == head; });
        if (it == whole.end()) whole.push_back({head, false, e.size});
        else it->size += e.size;
    }
    std::erase_if(v, [&](const Entry &e) {
        return std::any_of(whole.begin(), whole.end(), [&](const Entry &w) { return e.name.size() == w.name.size() + 4 && !e.name.compare(0, w.name.size(), w.name); });
    });
    v.insert(v.end(), whole.begin(), whole.end());
    return true;
}
Image *image_open(const std::string &path, u64 &size) {
    const std::string full = drive + path;
    struct stat st = {};
    const bool there = !drive.empty() && !::stat(full.c_str(), &st), folder = there && S_ISDIR(st.st_mode);
    auto im = std::make_unique<Image>();
    size = 0;
    for (int k = 0; k < (there && !folder ? 1 : 64); k++) {
        char tail[16] = "";
        if (folder) snprintf(tail, sizeof tail, "/%02d", k);
        else if (!there) snprintf(tail, sizeof tail, ".%03d", k + 1);
        struct stat ps = {};
        if (::stat((full + tail).c_str(), &ps) || S_ISDIR(ps.st_mode)) break;  // (the parts end at the first name that isn't there)
        const int fd = ::open((full + tail).c_str(), O_RDONLY);
        if (fd < 0 || ps.st_size <= 0) {
            if (fd >= 0) ::close(fd);
            return nullptr;
        }
        im->parts.push_back({fd, size, (u64)ps.st_size}), size += (u64)ps.st_size;
    }
    return im->parts.empty() ? nullptr : im.release();
}
bool image_read(Image *i, u64 at, void *to, size_t n) {
    u8 *p = (u8 *)to;
    for (const Image::Part &q : i->parts) {
        if (!n) break;
        if (at < q.from || at >= q.from + q.size) continue;
        size_t some = (size_t)std::min<u64>(n, q.from + q.size - at);
        if (lseek(q.fd, (off_t)(at - q.from), SEEK_SET) < 0) return false;
        for (; some;) {
            const ssize_t got = ::read(q.fd, p, some);
            if (got <= 0) return false;
            p += got, at += (u64)got, n -= (size_t)got, some -= (size_t)got;
        }
    }
    return !n;
}
void image_close(Image *i) { delete i; }
bool answers() {
    struct stat st = {};
    return !drive.empty() && !::stat((drive + "/").c_str(), &st);
}
bool told_of_change() {
    UEvent *const e = usbHsFsGetStatusChangeUserEvent();
    return e && R_SUCCEEDED(waitSingle(waiterForUEvent(e), 0));
}
#endif

// ------------------------------------------------------------ the names under "usb:"
std::vector<Entry> last_list;  // (the folder asked about last: a look at a folder asks for each of its names)
std::string last_path;
u32 last_taking = 0;

std::string inside(const char *path) {  // "usb:/a//b/" -> "/a/b"
    const char *const colon = strchr(path, ':');
    std::string s = "/";
    for (const char *p = colon ? colon + 1 : path; *p; p++)
        if (*p != '/' || s.back() != '/') s += *p;
    if (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}
bool look(const std::string &path, std::vector<Entry> &v) {
    if (!mounted) return false;
    if (last_taking != taking || last_path != path || last_list.empty()) {
        std::vector<Entry> now;
        if (!list(path, now)) return false;
        for (Entry &e : now)  // (a folder with a game's name that holds its parts is that file)
            if (e.dir && parts_name(e.name)) {
                u64 size = 0;
                if (Image *const i = image_open((path == "/" ? "" : path) + "/" + e.name, size)) image_close(i), e.dir = false, e.size = size;
            }
        last_list.swap(now), last_path = path, last_taking = taking;
    }
    return v = last_list, true;
}
bool find(const std::string &path, Entry &to) {
    if (!mounted) return false;
    if (path == "/") return to = {"", true, 0}, true;
    const size_t cut = path.rfind('/');
    std::vector<Entry> v;
    if (!look(cut ? path.substr(0, cut) : "/", v)) return false;
    for (const Entry &e : v)
        if (!strcasecmp(e.name.c_str(), path.c_str() + cut + 1)) return to = e, true;
    return false;
}

struct Open {  // (a file: newlib gives the room for it, zeroed or not)
    std::string path;
    Image *image;
    u64 size, at;
    u32 taking;
};
struct OpenDir {
    std::vector<Entry> list;
    size_t at;
};

// a file opened again after the drive was: false while there is none, or it isn't the same one
bool opened_again(Open &f) {
    if (f.taking == taking) return f.image;
    f.image = nullptr;  // (it went with the drive: image_close needs the one it was made with)
    u64 size = 0;
    Image *const i = image_open(f.path, size);
    if (!i) return false;
    if (size != f.size) return image_close(i), false;
    return f.image = i, f.taking = taking, true;
}
bool read_at(Open &f, u64 at, void *to, size_t n) {
    if (opened_again(f) && image_read(f.image, at, to, n)) return true;
    if (!playing || quitting) return false;
    LOG("[usb] a read failed: waiting for the drive\n");
    waits = true;
    bool ok = false;
    while (!ok && !quitting) {
        std::string why;
        if (f.taking == taking && f.image) image_close(f.image);
        f.image = nullptr;
        mounted = false, taking++;
#ifdef __SWITCH2__
        leave_drive();  // (libusbhsfs watches for the drive itself)
#endif
        mounted = take_drive(why, true);
        ok = mounted && opened_again(f) && image_read(f.image, at, to, n);
        if (!ok) svcSleepThread(300000000);
    }
    waits = false;
    LOG("[usb] %s\n", ok ? "the drive is back: the game goes on" : "no more waiting: the game is closing");
    return ok;
}

int fail(struct _reent *r, int e) { return r->_errno = e, -1; }

int dev_open(struct _reent *r, void *to, const char *path, int flags, int) {
    if ((flags & O_ACCMODE) != O_RDONLY) return fail(r, EROFS);
    std::lock_guard<std::recursive_mutex> l(lock);
    if (!mounted) return fail(r, ENODEV);
    const std::string p = inside(path);
    Entry e;
    if (!find(p, e)) return fail(r, ENOENT);
    if (e.dir) return fail(r, EISDIR);
    u64 size = 0;
    Image *const i = image_open(p, size);
    if (!i) return fail(r, EIO);
    new (to) Open{p, i, size, 0, taking};
    return 0;
}
int dev_close(struct _reent *, void *fd) {
    std::lock_guard<std::recursive_mutex> l(lock);
    Open *const f = (Open *)fd;
    if (f->image && f->taking == taking && mounted) image_close(f->image);
    f->~Open();
    return 0;
}
ssize_t dev_read(struct _reent *r, void *fd, char *to, size_t n) {
    std::lock_guard<std::recursive_mutex> l(lock);
    Open *const f = (Open *)fd;
    if (f->at >= f->size) return 0;
    n = (size_t)std::min<u64>(n, f->size - f->at);
    if (!n) return 0;
    if (!read_at(*f, f->at, to, n)) return fail(r, EIO);
    return f->at += n, (ssize_t)n;
}
off_t dev_seek(struct _reent *r, void *fd, off_t at, int from) {
    std::lock_guard<std::recursive_mutex> l(lock);
    Open *const f = (Open *)fd;
    const s64 to = (s64)at + (from == SEEK_SET ? 0 : from == SEEK_CUR ? (s64)f->at : (s64)f->size);
    if (to < 0) return fail(r, EINVAL);
    return f->at = (u64)to, (off_t)to;
}
void fill(struct stat *st, bool dir, u64 size) {
    memset(st, 0, sizeof *st);
    st->st_mode = dir ? S_IFDIR | 0555 : S_IFREG | 0444;
    st->st_nlink = 1, st->st_size = (off_t)size;
}
int dev_fstat(struct _reent *, void *fd, struct stat *st) { return fill(st, false, ((Open *)fd)->size), 0; }
int dev_stat(struct _reent *r, const char *path, struct stat *st) {
    std::lock_guard<std::recursive_mutex> l(lock);
    if (!mounted) return fail(r, ENODEV);
    Entry e;
    if (!find(inside(path), e)) return fail(r, ENOENT);
    return fill(st, e.dir, e.size), 0;
}
DIR_ITER *dev_diropen(struct _reent *r, DIR_ITER *d, const char *path) {
    std::lock_guard<std::recursive_mutex> l(lock);
    OpenDir *const o = new (d->dirStruct) OpenDir{{}, 0};
    if (look(inside(path), o->list)) return d;
    o->~OpenDir();
    return r->_errno = mounted ? ENOENT : ENODEV, nullptr;
}
int dev_dirreset(struct _reent *, DIR_ITER *d) { return ((OpenDir *)d->dirStruct)->at = 0, 0; }
int dev_dirnext(struct _reent *r, DIR_ITER *d, char *name, struct stat *st) {
    OpenDir *const o = (OpenDir *)d->dirStruct;
    if (o->at >= o->list.size()) return fail(r, ENOENT);
    const Entry &e = o->list[o->at++];
    snprintf(name, 256, "%s", e.name.c_str());
    if (st) fill(st, e.dir, e.size);
    return 0;
}
int dev_dirclose(struct _reent *, DIR_ITER *d) { return ((OpenDir *)d->dirStruct)->~OpenDir(), 0; }

}  // namespace

void add_device() {
    static devoptab_t t = {};
    if (t.name) return;
    t.name = "usb";
    t.structSize = sizeof(Open), t.dirStateSize = sizeof(OpenDir);
    t.open_r = dev_open, t.close_r = dev_close, t.read_r = dev_read, t.seek_r = dev_seek, t.fstat_r = dev_fstat, t.stat_r = t.lstat_r = dev_stat;
    t.diropen_r = dev_diropen, t.dirreset_r = dev_dirreset, t.dirnext_r = dev_dirnext, t.dirclose_r = dev_dirclose;
    AddDevice(&t);
}

bool open(std::string &why) {
    add_device();
    std::lock_guard<std::recursive_mutex> l(lock);
    if (mounted) return true;
    mounted = take_drive(why, false), taking++;
    LOG("[usb] %s\n", mounted ? described.c_str() : why.c_str());
    return mounted;
}
bool is_open() { return mounted; }
std::string about() {
    std::lock_guard<std::recursive_mutex> l(lock);
    return described;
}
void close() {
    give_up();
    std::lock_guard<std::recursive_mutex> l(lock);
    leave_drive();
    if (mounted) LOG("[usb] let go\n");
    mounted = false, taking++;
    quitting = false;
}
bool changed() {
    std::lock_guard<std::recursive_mutex> l(lock);
    return mounted && told_of_change() && !answers();
}
void in_game(bool on) { playing = on; }
bool waiting() { return waits; }
void give_up() { quitting = true; }

}  // namespace usb
#endif
