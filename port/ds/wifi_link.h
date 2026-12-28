// What carries a DS's wireless frames to the other consoles (wifi_link.cpp), over the same link the 3DS games' local play uses
// (runtime/localplay.h). A DS that sends beacons is a room of that link: its beacon is what the room says about itself, so the others
// hear it without being on its network yet, and get on it when their game chooses it. Every frame goes between the room's DS and the
// others, never between two of these, as in the DS's own play.
//
// Times are the sender's own system cycles (Ds::sys_cycles). The room's DS says how far its time has got, so the others neither run
// ahead of it nor answer late: wifi.cpp.
//
// An answer goes to the room's DS as soon as its game has it ready (READY), not when it is asked for: games have it a couple of
// milliseconds before, and that hides the way there and back, which the room's DS would otherwise stand still for at every command.
//
// Two DSs at this console, in the same program, need none of it: their frames go from one to the other in memory (wifi_here.h), and what
// is below is asked of that instead.
#pragma once
#include "ds.h"
#include "wifi_here.h"

namespace ds::link {

using dshere::Packet;
using dshere::Room;
using dshere::Want;
using dshere::NOTHING, dshere::HOST, dshere::LOOK;
using dshere::FRAME, dshere::REPLY, dshere::TIME, dshere::STATUS, dshere::BYE, dshere::READY;

#ifdef DS_SEAT  // (which of this console's DSs this copy of the runtime is: core.h)
constexpr int k_seat = DS_SEAT;
#else
constexpr int k_seat = 0;
#endif
constexpr bool k_first = !k_seat;  // (the other consoles are the first one's to talk to)
inline bool here() { return !k_first || dshere::on(); }

// ---- by the network, or the console's own wireless (wifi_link.cpp)
namespace net {
bool available();                        // the player's option, and the hardware
void want(Want w);                       // what this DS is doing (cheap: called often)
void beacon(const std::vector<u8> &frame, u64 us);  // HOST: the beacon just sent
void rooms(std::vector<Room> &out);      // LOOK: the ones heard
bool join(const u8 mac[6]);              // on to that room's network; takes the seconds a radio takes
void leave();
bool joined(u8 mac[6] = nullptr);
void set_self(const u8 mac[6], int aid); // who this DS is to the room
void send(const Packet &p);              // HOST: to every DS in the room; else to the room's
bool next(Packet &p);                    // the oldest received (not REPLY)
bool wait(int ms);                       // until there is one
bool known(const u8 mac[6]);             // HOST: a DS that is in the room
unsigned aids();                         // HOST: the numbers in use, a bit each
u64 ready(unsigned wanted, u64 after);   // HOST: the answers of these DSs that are here before the command goes out (Packet::took); only
                                         // the ones made after that time, the last command's: an older one is from a DS that is behind
bool reply(u64 at, int aid, Packet &p);  // HOST: that DS's answer to the command of that time, waited for if it may still come
int consoles();                          // HOST: how many others are in the room
u32 asked_again();                       // and the frames sent once more
u32 were_ready();                        // and the answers that were here before they were asked for
u64 waited_ns();                         // the time spent waiting since the last call, for the log
u64 waited_most_ns();                    // and the longest of them
void stop();                             // the game ended
}  // namespace net

// ---- by whichever it is
#define DS_LINK(type, name, takes, net_takes, ...)           \
    inline type name takes {                                 \
        if constexpr (k_first)                               \
            if (!here()) return net::name net_takes;         \
        return dshere::name(k_seat __VA_OPT__(, ) __VA_ARGS__); \
    }
DS_LINK(void, want, (Want w), (w), w)
DS_LINK(void, beacon, (const std::vector<u8> &frame, u64 us), (frame, us), frame, us)
DS_LINK(void, rooms, (std::vector<Room> &out), (out), out)
DS_LINK(bool, join, (const u8 mac[6]), (mac), mac)
DS_LINK(void, leave, (), ())
DS_LINK(bool, joined, (u8 mac[6] = nullptr), (mac), mac)
DS_LINK(void, set_self, (const u8 mac[6], int aid), (mac, aid), mac, aid)
DS_LINK(void, send, (const Packet &p), (p), p)
DS_LINK(bool, next, (Packet &p), (p), p)
DS_LINK(bool, known, (const u8 mac[6]), (mac), mac)
DS_LINK(unsigned, aids, (), ())
DS_LINK(u64, ready, (unsigned wanted, u64 after), (wanted, after), wanted, after)
DS_LINK(int, reply, (u64 at, int aid, Packet &p, u64 now), (at, aid, p), at, aid, p, now)  // (now: the asker's own time; 2: not yet)
DS_LINK(int, consoles, (), ())
DS_LINK(u32, were_ready, (), ())
DS_LINK(u64, waited_ns, (), ())
DS_LINK(u64, waited_most_ns, (), ())
#undef DS_LINK
inline bool available() {
    if constexpr (k_first)
        if (!here()) return net::available();
    return true;
}
inline u32 asked_again() {
    if constexpr (k_first)
        if (!here()) return net::asked_again();
    return 0;
}
inline void stop() {
    if constexpr (k_first) net::stop();
}

}  // namespace ds::link
