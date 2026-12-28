// The sound on the console (audio.cpp)
#pragma once
#include <switch.h>

namespace gbxaudio {
bool open();                      // false: no sound
void push(const s16 *lr, int n);  // stereo samples at 48000 Hz
void clear();                     // what waits is dropped (a pause, another game)
u32 take_underruns();             // the times it ran out since the last call
void close();
}  // namespace gbxaudio
