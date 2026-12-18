// A USB drive's files as "usb:/...", read only (usb_switch.cpp).
#pragma once
#include <string>
namespace usb {
constexpr const char *k_root = "usb:";
void add_device();                 // the name "usb:" for the C library's calls. It touches no drive: every path fails until open()
bool open(std::string &why);       // takes the drive (a few seconds); true at once if it is taken already
bool is_open();
void close();                      // lets go of it: before this program ends, or the next one finds it in use
std::string about();               // the drive, and how fast it reads, for the player
bool changed();                    // with it open: whether it was taken out
void in_game(bool on);             // on: a read that fails waits for the drive to come back, instead of failing
bool waiting();                    // a read is waiting so
void give_up();                    // the program is closing: no read waits any more
inline bool on_drive(const std::string &path) { return path.compare(0, 4, k_root) == 0; }
}
