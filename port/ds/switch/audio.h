// The DS's sound on the console (audio.cpp)
#pragma once
#include <switch.h>

namespace dsaudio {
bool open();                         // false: no sound (audout isn't there)
void push(const s16 *lr, int n);     // stereo samples at 32728 Hz, as spu.cpp makes them
u32 take_underruns();                // the buffers that ran out of sound since the last call
void close();                        // at the end: the feeder ended, the output closed
}  // namespace dsaudio
