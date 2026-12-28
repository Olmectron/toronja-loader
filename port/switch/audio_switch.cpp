// Audio output through audout: the DSP HLE mixes stereo at 32728 Hz into a ring, and a feeder thread resamples it to the 48 kHz the
// console plays and hands audout four buffers in turn.
#include <switch.h>

#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <thread>

#include "audio/host.h"
#include "audio_iface.h"
#include "share_switch.h"

namespace {
constexpr u32 IN_RATE = 32728;
constexpr u32 RING = 16384;          // stereo samples, a power of two
constexpr u32 CUSHION = 1600;        // aimed backlog: about 50 ms at 32728 Hz
constexpr u32 OUT_FRAMES = 1024;     // per audout buffer: 21 ms at 48 kHz
constexpr u32 NBUF = 4;
constexpr size_t BUF_BYTES = (OUT_FRAMES * 2 * sizeof(s16) + 0xfff) & ~(size_t)0xfff;

audio::hle::Sample ring[RING];
std::atomic<u32> wr{0}, rd{0};
std::atomic<float> gain{1.0f};
bool started;
AudioOutBuffer bufs[NBUF];
s16 *bufmem[NBUF];
u32 out_rate = 48000;
std::atomic<u32> in_rate{IN_RATE * 256};  // (switch_sound_rate; 1/256 Hz)
u64 phase;  // input position in 16.16 fixed point, relative to rd
std::atomic<u32> underruns{0};  // buffers that ran out of sound (the watchdog's count)

void fill(s16 *out) {
    const u64 step = ((u64)in_rate.load(std::memory_order_relaxed) << 8) / out_rate;
    u32 r = rd.load(std::memory_order_acquire);
    const u32 w = wr.load(std::memory_order_acquire);
    u32 avail = w - r;
    if (avail > CUSHION * 4) {  // far behind (a stall): drop to the cushion instead of playing late from now on
        r = w - CUSHION;
        avail = CUSHION;
        phase = 0;
    }
    const float g = gain.load(std::memory_order_relaxed);
    for (u32 i = 0; i < OUT_FRAMES; i++) {
        const u32 ip = (u32)(phase >> 16);
        if (ip + 1 >= avail) {  // underrun: silence for the rest of this buffer
            underruns++;
            std::memset(out + i * 2, 0, (OUT_FRAMES - i) * 4);
            break;
        }
        const s32 f = (s32)(phase & 0xffff);
        const audio::hle::Sample &a = ring[(r + ip) % RING], &b = ring[(r + ip + 1) % RING];
        for (int c = 0; c < 2; c++) {
            const s32 v = a[c] + (((s32)b[c] - a[c]) * f >> 16);
            out[i * 2 + c] = (s16)std::clamp((s32)(v * g), -32768, 32767);
        }
        phase += step;
    }
    const u32 used = std::min<u32>((u32)(phase >> 16), avail);
    phase -= (u64)used << 16;
    rd.store(r + used, std::memory_order_release);
}

void feeder() {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);  // above the rest: sound that's late is heard
    for (u32 i = 0; i < NBUF; i++) {
        fill(bufmem[i]);
        audoutAppendAudioOutBuffer(&bufs[i]);
    }
    for (;;) {
        AudioOutBuffer *done = nullptr;
        u32 count = 0;
        if (R_FAILED(audoutWaitPlayFinish(&done, &count, UINT64_MAX)) || !done) continue;
        fill((s16 *)done->buffer);
        audoutAppendAudioOutBuffer(done);
    }
}
}  // namespace

// the sound made this many times faster (the 3DS's 59.83 VBlanks a second at the display's 60)
void switch_sound_rate(double times) { in_rate = (u32)(IN_RATE * 256 * times + 0.5); }

u32 switch_audio_underruns() { return underruns.exchange(0); }

namespace audio {
void init() {
    if (R_FAILED(audoutInitialize()) || R_FAILED(audoutStartAudioOut())) {
        LOG("[audio] audout unavailable: no sound\n");
        return;
    }
    out_rate = audoutGetSampleRate() ? audoutGetSampleRate() : 48000;
    for (u32 i = 0; i < NBUF; i++) {
        bufmem[i] = (s16 *)memalign(0x1000, BUF_BYTES);
        std::memset(bufmem[i], 0, BUF_BYTES);
        bufs[i] = {};
        bufs[i].buffer = bufmem[i];
        bufs[i].buffer_size = BUF_BYTES;
        bufs[i].data_size = OUT_FRAMES * 2 * sizeof(s16);
        bufs[i].data_offset = 0;
    }
    started = true;
    std::thread(feeder).detach();
}
void set_volume(float v) { gain = std::clamp(v, 0.0f, 1.0f); }
namespace hle {
void host_output(const Sample *samples, size_t n) {
    share::audio((const s16 *)samples, n);  // (a receiver that asked for the sound: share_switch.cpp)
    if (!started) return;
    u32 w = wr.load(std::memory_order_relaxed);
    const u32 r = rd.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; i++) {
        if (w - r >= RING - 1) break;  // full: the feeder is stuck; drop what doesn't fit
        ring[w % RING] = samples[i];
        w++;
    }
    wr.store(w, std::memory_order_release);
}
int host_queued() { return started ? (int)(wr - rd) : -1; }
}  // namespace hle
}  // namespace audio
