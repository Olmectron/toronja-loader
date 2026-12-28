// The DS's sound through audout (as port/switch/audio_switch.cpp does for the 3DS): spu.cpp mixes stereo at 32728 Hz into a ring,
// and a feeder thread resamples it to the console's 48 kHz and hands audout four buffers in turn.
#include "audio.h"
#include "../../switch/share_switch.h"

#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <atomic>

namespace dsaudio {
namespace {
constexpr u32 k_in_rate = 32728;
constexpr u32 k_ring = 16384;       // stereo samples, a power of two
constexpr u32 k_cushion = 1600;     // the backlog aimed at: about 50 ms
constexpr u32 k_out_frames = 1024;  // an audout buffer: 21 ms at 48 kHz
constexpr u32 k_bufs = 4;
constexpr size_t k_buf_bytes = (k_out_frames * 2 * sizeof(s16) + 0xfff) & ~(size_t)0xfff;

s16 ring[k_ring * 2];
std::atomic<u32> wr{0}, rd{0};
std::atomic<u32> underruns{0};
bool started;
AudioOutBuffer bufs[k_bufs];
s16 *bufmem[k_bufs];
u32 out_rate = 48000;
u64 phase;  // the input's position, 16.16, from rd

void fill(s16 *out) {
    u32 r = rd.load(std::memory_order_acquire);
    const u32 w = wr.load(std::memory_order_acquire);
    u32 avail = w - r;
    if (avail > k_cushion * 4) {  // far behind (a stall): back to the cushion, not late from then on
        r = w - k_cushion;
        avail = k_cushion;
        phase = 0;
    }
    // the DS makes its sound a little faster than it's played (the display's 60 Hz, not its 59.83), and slower when a frame runs
    // late: played a little faster when there's more, up to 2% slower when there's less (heard less than a gap)
    const double ahead = std::clamp(((double)avail - k_cushion) / k_cushion, -1.0, 1.0);
    const u64 step = (u64)(((double)k_in_rate / out_rate) * (1.0 + ahead * (ahead < 0 ? 0.02 : 0.005)) * 65536.0);
    for (u32 i = 0; i < k_out_frames; i++) {
        const u32 ip = (u32)(phase >> 16);
        if (ip + 1 >= avail) {  // ran out: silence for the rest of this buffer
            underruns++;
            memset(out + i * 2, 0, (k_out_frames - i) * 4);
            break;
        }
        const s32 f = (s32)(phase & 0xffff);
        const s16 *a = ring + ((r + ip) % k_ring) * 2, *b = ring + ((r + ip + 1) % k_ring) * 2;
        for (int c = 0; c < 2; c++) out[i * 2 + c] = (s16)(a[c] + ((((s32)b[c] - a[c]) * f) >> 16));
        phase += step;
    }
    const u32 used = std::min<u32>((u32)(phase >> 16), avail);
    phase -= (u64)used << 16;
    rd.store(r + used, std::memory_order_release);
}

Thread thread;
std::atomic<bool> quit{false};

void feeder(void *) {
    for (u32 i = 0; i < k_bufs; i++) {
        fill(bufmem[i]);
        audoutAppendAudioOutBuffer(&bufs[i]);
    }
    while (!quit.load(std::memory_order_acquire)) {
        AudioOutBuffer *done = nullptr;
        u32 count = 0;
        if (R_FAILED(audoutWaitPlayFinish(&done, &count, 100000000)) || !done) continue;  // (a look at quit each 0.1 s at most)
        fill((s16 *)done->buffer);
        audoutAppendAudioOutBuffer(done);
    }
}
}  // namespace

bool open() {
    if (R_FAILED(audoutInitialize()) || R_FAILED(audoutStartAudioOut())) {
        fprintf(stderr, "[audio] audout isn't there: no sound\n");
        return false;
    }
    out_rate = audoutGetSampleRate() ? audoutGetSampleRate() : 48000;
    for (u32 i = 0; i < k_bufs; i++) {
        bufmem[i] = (s16 *)memalign(0x1000, k_buf_bytes);
        memset(bufmem[i], 0, k_buf_bytes);
        bufs[i] = {};
        bufs[i].buffer = bufmem[i];
        bufs[i].buffer_size = k_buf_bytes;
        bufs[i].data_size = k_out_frames * 2 * sizeof(s16);
    }
    started = true;
    // (above the rest, sound that's late is heard; on core 1 with the presenter, which mostly waits)
    if (R_FAILED(threadCreate(&thread, feeder, nullptr, nullptr, 0x8000, 0x2b, 1)) || R_FAILED(threadStart(&thread))) {
        fprintf(stderr, "[audio] its thread couldn't start: no sound\n");
        audoutStopAudioOut();
        audoutExit();
        started = false;
        return false;
    }
    fprintf(stderr, "[audio] the sound plays at %u Hz\n", out_rate);
    return true;
}

void push(const s16 *lr, int n) {
    share::audio(lr, (size_t)n);  // (another console that asked for the sound)
    if (!started) return;
    u32 w = wr.load(std::memory_order_relaxed);
    const u32 r = rd.load(std::memory_order_acquire);
    for (int i = 0; i < n; i++) {
        if (w - r >= k_ring - 1) break;  // full: the feeder is stuck; what doesn't fit is dropped
        memcpy(ring + (w % k_ring) * 2, lr + i * 2, 4);
        w++;
    }
    wr.store(w, std::memory_order_release);
}

u32 take_underruns() { return underruns.exchange(0); }

void close() {
    if (!started) return;
    // (the feeder ends before the program does: a thread left running after it is unloaded runs code no longer there)
    quit.store(true, std::memory_order_release);
    threadWaitForExit(&thread);
    threadClose(&thread);
    audoutStopAudioOut();
    audoutExit();
    started = false;
}

}  // namespace dsaudio
