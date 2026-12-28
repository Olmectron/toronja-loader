// The console's clocks and how busy it is, for "Show clocks and load": read, never set
#pragma once
#include <switch.h>

namespace gbxread {
struct Readings {
    u32 mhz[3] = {};                 // CPU, GPU, memory; 0: not known
    int load[3] = {-1, -1, -1};      // of 100, the same three; -1: not known. The CPU's: of the core that does most
};
const Readings &read();              // since the last time: once a second or so, by the thread that plays
void end();                          // what it opened is closed
}  // namespace gbxread
