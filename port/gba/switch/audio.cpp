// The sound through audout: the machine's 48 kHz go into a ring, and a thread hands them over in small buffers, a little faster or slower as
// more or fewer wait. That also takes up the difference between the game's frames (59.73 a second) and the display's (60).
#include "audio.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>

namespace gbxaudio {
namespace {
constexpr u32 k_ring = 16384, k_aim = 1700, k_frames = 512, k_bufs = 4;  // (aim: what should wait, 35 ms)
s16 *ring;  // k_ring of two
std::atomic<u32> wr{0}, rd{0}, ran_out{0};
std::atomic<bool> quit{false}, flush{false};
bool started, starved = true;
AudioOutBuffer bufs[k_bufs];
Thread thread;
u64 phase;  // 32 bits of fraction, from rd
s16 last[2];

void fill(s16 *out) {
    u32 r = rd.load(std::memory_order_relaxed);
    const u32 w = wr.load(std::memory_order_acquire);
    if (flush.exchange(false)) r = w, starved = true, phase = 0;
    u32 have = w - r;
    if (have > k_aim * 4) r = w - k_aim, have = k_aim, phase = 0;  // (far behind, after a stop)
    if (starved && have < k_aim) {  // wait for enough, rather than go on in pieces
        for (u32 i = 0; i < k_frames; i++)
            for (int c = 0; c < 2; c++) out[i * 2 + c] = last[c] = (s16)(last[c] * 250 / 256);
        rd.store(r, std::memory_order_release);
        return;
    }
    starved = false;
    const double off = std::clamp(((double)have - k_aim) / k_aim, -1.0, 1.0);
    const u64 step = (u64)((1.0 + off * 0.01) * 4294967296.0);
    for (u32 i = 0; i < k_frames; i++) {
        const u32 at = (u32)(phase >> 32);
        if (at + 1 >= have) {
            ran_out++, starved = true;
            for (; i < k_frames; i++)
                for (int c = 0; c < 2; c++) out[i * 2 + c] = last[c] = (s16)(last[c] * 250 / 256);
            break;
        }
        const s32 f = (s32)(phase >> 17 & 0x7fff);
        const s16 *a = ring + (r + at) % k_ring * 2, *b = ring + (r + at + 1) % k_ring * 2;
        for (int c = 0; c < 2; c++) out[i * 2 + c] = last[c] = (s16)(a[c] + (((b[c] - a[c]) * f) >> 15));
        phase += step;
    }
    const u32 used = std::min((u32)(phase >> 32), have);
    phase -= (u64)used << 32;
    rd.store(r + used, std::memory_order_release);
}
void feeder(void *) {
    for (AudioOutBuffer &b : bufs) fill((s16 *)b.buffer), audoutAppendAudioOutBuffer(&b);
    while (!quit) {
        AudioOutBuffer *done = nullptr;
        u32 n = 0;
        if (R_FAILED(audoutWaitPlayFinish(&done, &n, 100000000)) || !done) continue;
        fill((s16 *)done->buffer);
        audoutAppendAudioOutBuffer(done);
    }
}
}  // namespace

bool open() {
    if (R_FAILED(audoutInitialize())) return fprintf(stderr, "[audio] audout isn't there: no sound\n"), false;
    if (!ring) ring = (s16 *)calloc(k_ring, 4);
    if (!ring) return audoutExit(), false;
    bool ok = R_SUCCEEDED(audoutStartAudioOut());
    for (AudioOutBuffer &b : bufs) {
        b = {};
        b.buffer = memalign(0x1000, 0x1000);
        memset(b.buffer, 0, 0x1000);
        b.buffer_size = 0x1000, b.data_size = k_frames * 4;
    }
    quit = false;
    ok = ok && R_SUCCEEDED(threadCreate(&thread, feeder, nullptr, nullptr, 0x8000, 0x2b, 1));
    if (ok && R_FAILED(threadStart(&thread))) threadClose(&thread), ok = false;
    if (!ok) {
        audoutExit(), fprintf(stderr, "[audio] it couldn't start: no sound\n");
        for (AudioOutBuffer &b : bufs) free(b.buffer);
        return free(ring), ring = nullptr, false;
    }
    return started = true;
}
void push(const s16 *lr, int n) {
    if (!started) return;
    u32 w = wr.load(std::memory_order_relaxed);
    const u32 r = rd.load(std::memory_order_acquire);
    for (int i = 0; i < n && w - r < k_ring - 1; i++, w++) memcpy(ring + w % k_ring * 2, lr + i * 2, 4);
    wr.store(w, std::memory_order_release);
}
void clear() { flush = true; }
u32 take_underruns() { return ran_out.exchange(0); }
void close() {
    if (!started) return;
    quit = true;  // (its thread ends before the program does: its code goes away with it)
    threadWaitForExit(&thread), threadClose(&thread);
    audoutStopAudioOut(), audoutExit();
    for (AudioOutBuffer &b : bufs) free(b.buffer);
    free(ring), ring = nullptr;
    started = false;
}

}  // namespace gbxaudio
