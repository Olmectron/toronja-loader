// What the Switch build leaves out: the Metal renderer (the software rasterizer stands in), cloud saves, and the desktop-only hooks of
// the original frontend.
#include <unistd.h>
#include <malloc.h>
#include <algorithm>
#include <cstring>

#include <atomic>
#include <mutex>
#include <string>

#include "gpu/pica.h"
#include "rt.h"

void cloud_deleted() {}
void cloud_restored() {}
void cloud_save_written() {}
std::atomic<u32> g_live_host;
std::atomic<int> g_winshot_request;

// (the GPU backend, gpu::metal_*, is gl_backend.cpp)

namespace onescreen {
u32 host_mask(const char *) { return 0; }
}
namespace stacks {
void save_written(const std::string &) {}
}

// ---- pthread_detach
// devkitA64 r30's newlib implements pthread_detach (and so std::thread::detach) with __syscall_thread_detach, which libnx 4.12.0 (the
// release, 2026-09) doesn't have: only its master does. Without it every detach returns ENOSYS, and std::thread::detach throws
// std::system_error "Function not implemented", which ended the game in gpu::init on a console (the GPU pool detaches its workers).
// This one is weak, so a libnx that has its own wins. libnx 4.12's thread record is { Thread thr; void *rc; }, and a thread that returns
// only calls threadExit(): what it leaves (its stack, its handle, the record) is join's to free. Detached threads go on a list instead,
// and the ones that have ended are freed at the next detach and whenever the frontend calls switch_reap_threads().
#include <switch.h>

#include <vector>

struct __pthread_t {
    Thread thr;
    void *rc;
};

static std::mutex detached_m;
static std::vector<__pthread_t *> detached;

extern "C" void switch_reap_threads() {
    std::lock_guard<std::mutex> lk(detached_m);
    for (size_t i = 0; i < detached.size();) {
        __pthread_t *t = detached[i];
        if (R_SUCCEEDED(svcWaitSynchronizationSingle(t->thr.handle, 0))) {  // signalled: the thread has ended
            threadClose(&t->thr);  // its handle, and its stack when libnx allocated it
            free(t);               // (libnx's __libnx_alloc is malloc)
            detached[i] = detached.back();
            detached.pop_back();
        } else {
            i++;
        }
    }
}

extern "C" __attribute__((weak)) int __syscall_thread_detach(__pthread_t *thread) {
    if (!thread || thread == (__pthread_t *)~(uintptr_t)0) return 0;  // the main thread: nothing to free
    {
        std::lock_guard<std::mutex> lk(detached_m);
        detached.push_back(thread);
    }
    switch_reap_threads();
    return 0;
}

// devkitA64's newlib, like devkitPPC's, has neither of these. One lock: a seek and another thread's read must not interleave.
//
// A read or a write straight on guest memory goes through a buffer of this file's instead. The file system is another process, and for
// the length of the request Horizon takes the caller's pages away from it: the whole pages inside a buffer being read into can't be
// touched at all, and the ones inside a buffer being written from can't be written. Any other thread that does meanwhile gets a data
// abort, and guest memory is every thread's: game P game P's sound thread decoding a cry while the game read its models in
// (decode_adpcm, on an address well inside the block, five crash reports), and a game thread reading its heap during another's read
// (Switch, 2026-11-22). With the copy the pages locked are this buffer's, which nothing else reads.
extern u8 *g_mem;
static std::mutex file_lock;
static u8 *bounce;
static constexpr size_t BOUNCE = 1 << 20;
static bool in_guest(const void *p) { return g_mem && (const u8 *)p >= g_mem && (const u8 *)p < g_mem + 0x20010000u; }

extern "C" ssize_t pread(int fd, void *buf, size_t n, off_t off) {
    std::lock_guard<std::mutex> lk(file_lock);
    if (lseek(fd, off, SEEK_SET) < 0) return -1;
    if (!in_guest(buf)) return read(fd, buf, n);
    if (!bounce) bounce = (u8 *)memalign(0x1000, BOUNCE);
    if (!bounce) return -1;
    size_t done = 0;
    while (done < n) {
        const size_t want = std::min(n - done, BOUNCE);
        const ssize_t got = read(fd, bounce, want);
        if (got < 0) return done ? (ssize_t)done : -1;
        memcpy((u8 *)buf + done, bounce, (size_t)got);
        done += (size_t)got;
        if ((size_t)got < want) break;
    }
    return (ssize_t)done;
}
extern "C" ssize_t pwrite(int fd, const void *buf, size_t n, off_t off) {
    std::lock_guard<std::mutex> lk(file_lock);
    if (lseek(fd, off, SEEK_SET) < 0) return -1;
    if (!in_guest(buf)) return write(fd, buf, n);
    if (!bounce) bounce = (u8 *)memalign(0x1000, BOUNCE);
    if (!bounce) return -1;
    size_t done = 0;
    while (done < n) {
        const size_t want = std::min(n - done, BOUNCE);
        memcpy(bounce, (const u8 *)buf + done, want);
        const ssize_t put = write(fd, bounce, want);
        if (put < 0) return done ? (ssize_t)done : -1;
        done += (size_t)put;
        if ((size_t)put < want) break;
    }
    return (ssize_t)done;
}
