// clocks_switch.cpp: the console's CPU, GPU and memory clocks for one game (the in-game menu's Advanced > Overclocking)
#pragma once
#include <vector>

namespace clocks {
// What a game can set, each kept in its own file of options (launch_switch.cpp) in MHz, 0 for the system's: the GPU has one for
// handheld play and one for docked, as the console's own clocks differ between them.
enum Domain { CPU, GPU_HANDHELD, GPU_DOCKED, MEM, COUNT };
// The MHz a domain offers, lowest first (the system's own is apart: 0). Past official_max needs an overclocking setup on the console.
const std::vector<int> &steps(int d);
int official_max(int d);
const char *name(int d);  // "CPU", "GPU handheld", ...
// The clocks this game asks for, applied now and kept: tick puts them back when the console changes them (docking, its fast-load
// mode, HOME). 0 leaves a domain to the system (put back to the system's if this changed it).
void set(const int mhz[COUNT]);
// every clock back to the system's (Restore default options, and before the game closes)
void release();
void tick();                // the watchdog, every 2 s
void boosting(bool on);     // the console's fast-load mode is on (the shaders' preload): the CPU is left to it meanwhile
void read(unsigned hz[3]);  // the clocks running now: CPU, GPU, memory, in Hz (0: can't be read)
// What happened to a domain's request: 0 runs as asked (or none), 1 the console refused it (a clock it doesn't have, or past what it
// allows), 2 something else keeps changing it (a clock sysmodule, sys-clk or the like, with a profile for this game).
int state(int d);
int running_mhz(int d);  // what the domain runs at now, 0 unknown (the GPU's of the mode the console is not in: 0)
}  // namespace clocks
