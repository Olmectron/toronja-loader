// Game Boy Advances on a GameCube's (or Wii's) controller ports, each a Switch of its own running this program: what the program that runs
// the GameCube's game needs. It has no more to it than controllers have: commands of one to five bytes, answered at once.
//
// A command and its answer never cross the network. The console with the GameCube's game runs each Advance too, unseen, and answers from
// it; the player's console is sent what was asked of that machine and when, and runs the same again to show it. Only the buttons come the
// other way. So a game may ask as often as it likes, and the network's delay is only felt in the buttons. A cartridge's file that isn't on
// this card comes from the player's console, a little each field, and stays in memory only; nobody is `there` until it has. Or there is
// none: a game may send its own program to an Advance with no cartridge.
//
//     JoyPorts j;
//     j.open("Toronja", JOY_NETWORK, 0b0010);          // ports 2; false: no network. Again and again is fine
//     each field:         j.field(t);                   // runs them up to t, sends, receives. t: in cycles of 16777216 Hz, never less than before
//     the serial device:  j.there(port)                 // a kind of controller 0x0004, or nothing plugged in
//                         n = j.command(port, t, out, out_n, in);   // 0: no answer. t may be later than the last field's
//     j.close();
//
// Not from two threads at once. `run` may be called at any time to bring one up to t early (from another core, while nothing else is).
#pragma once
#include "common.h"

#include <memory>

namespace gbx {

enum { JOY_WIRELESS = 1, JOY_NETWORK = 2 };  // the consoles' own local wireless (the same title on both), or the network they are on

struct JoyPorts {
    JoyPorts();
    ~JoyPorts();
    bool open(const char *room, int how, u32 ports, const char *base = "sdmc:/3ds-nx");
    void close();
    bool is_open() const;
    void field(u64 t);
    void run(int port, u64 t);
    bool there(int port) const;
    int command(int port, u64 t, const u8 *out, int out_n, u8 *in);  // in: room for 5 bytes
    std::string player(int port) const;                              // what to call who is there
    std::string said();                                              // something to tell the player, once ("" nothing)

  private:
    struct In;
    std::unique_ptr<In> in;
};

}  // namespace gbx
