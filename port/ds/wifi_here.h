// The DSs at this console (or PC): what carries the wireless frames of two that run at once in this program, each with its own player. They
// are a hand's breadth apart, so there is no radio and no network: a frame is in the other's hands at once, none is lost, and both keep one
// time (Ds::sys_cycles, the same for all of them at each picture's end). One runs ahead of another only as far as nobody can notice: a DS
// in a room waits for the room's when it is further than a frame's preamble (wifi.cpp), and the room's waits for the answers to its
// commands, each of them only while the other is running. (It isn't told when the next command is due, as other consoles are, wifi.cpp's
// quiet_for: one that comes sooner would find this DS too far ahead to answer it, and here nothing is gained by it.)
//
// The runtime is in the program twice (core.h), and this once: it knows nothing of a DS but its place (seat: 0 player 1's, 1 player 2's).
#pragma once
#include <stdint.h>
#include <atomic>
#include <vector>

namespace dshere {

// what goes from one DS to another, here or by a network (wifi_link.h)
enum Kind : uint8_t { FRAME = 1, REPLY, TIME, STATUS, BYE, READY };
struct Packet {
    uint8_t kind = FRAME;
    uint8_t aid = 0;        // REPLY, STATUS, READY: whose (the DS's number in the room, 1 to 15; 0: none yet)
    uint8_t rate = 0x14;    // the frame's (0x0a: 1 Mbit/s, 0x14: 2)
    uint64_t at = 0;        // the sender's time; a REPLY's: the command's it answers; a READY's: when it was made, in the time of the room's DS
    uint32_t ahead = 0;     // the sender sends nothing else for this many cycles
    uint64_t took = 0;      // READY, REPLY: which answer it is (1 to 15, and round again; 0: none). A command: the ones that are here already,
                            // four bits a DS; its acknowledgement: the ones it was answered with
    std::vector<uint8_t> frame;  // with its IEEE header, without its checksum
};
struct Room {
    uint8_t mac[6];
    std::vector<uint8_t> beacon;
    uint64_t us;  // its microsecond counter, now
};
enum Want { NOTHING, HOST, LOOK };

constexpr int k_seats = 2;
extern std::atomic<bool> several;
inline bool on() { return several.load(std::memory_order_relaxed); }  // more than one DS here: they hear each other, and no other console
void open();                       // from now on, with nobody in a room
void close();
void picture_begins();             // for all of them, before any of them runs
void picture_ends(int seat);       // it has run its own: nobody waits for one that doesn't run
void told(int seat, uint64_t now); // its time (often: each time its chip is looked at)
uint64_t room_time(int seat);      // the time of the DS whose room this one is in (~0: in none, or that one has ended its picture)
void wait_room(int seat, uint64_t until);  // until it is that, or something came from it

// as wifi_link.h's, each for one of them
void want(int seat, Want w);
void beacon(int seat, const std::vector<uint8_t> &frame, uint64_t us);
void rooms(int seat, std::vector<Room> &out);
bool join(int seat, const uint8_t mac[6]);
void leave(int seat);
bool joined(int seat, uint8_t mac[6]);
void set_self(int seat, const uint8_t mac[6], int aid);
void send(int seat, const Packet &p);
bool next(int seat, Packet &p);
bool known(int seat, const uint8_t mac[6]);
unsigned aids(int seat);
uint64_t ready(int seat, unsigned wanted, uint64_t after);
int reply(int seat, uint64_t at, int aid, Packet &p, uint64_t now);  // 0: none; 1: here it is; 2: it can only come in that DS's next picture
int consoles(int seat);
uint32_t were_ready(int seat);
uint64_t waited_ns(int seat);
uint64_t waited_most_ns(int seat);

}  // namespace dshere
