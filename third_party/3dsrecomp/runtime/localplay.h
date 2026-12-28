// The host's link to other consoles nearby, for nwm::UDS, the 3DS's local wireless play (services/uds.cpp). A port with one defines
// these; uds.cpp has weak defaults with none at all, which a game sees as a 3DS with nobody around. No kernel types here, so any port
// file can include it.
//
// What a port gives is small: a way to be found (host), to find (scan), to get on a found host's network (join), and datagrams between
// addresses on it. Who is in the room, node numbers, the game's data channels: all of that is uds.cpp's, the same on every port, so two
// ports with the same kind of link can play together.
//
// Threads: the calls marked (lock released) are made with the kernel lock released (run_blocked) and may take the seconds a radio takes;
// the others must come back at once. The receiver is called on a thread of the port's own, with no lock held.
#pragma once
#include <cstddef>
#include <cstdint>

namespace localplay {

constexpr size_t ADVERT_MAX = 384;  // what a host says about its room to those looking (the Switch's local wireless has this much)
constexpr size_t PACKET_MAX = 1600;

// A room found by scan
struct Found {
    uint32_t addr;    // the host's address where it's known before joining (a shared network), 0 where join finds it
    uint16_t advert_size;
    uint8_t advert[ADVERT_MAX];
    uint32_t token;   // the port's own, for join
};

using Receiver = void (*)(uint32_t from, const uint8_t *data, size_t size);

// Whether this console has a link at all (the player's option, and the hardware). Without one nothing below is called.
bool available();
// (lock released) The game started local play: the link brought up.
bool start(Receiver receiver);
// (lock released) The game ended local play: everything undone.
void stop();
// This console to the others: a seed no other console has, its player's name (UTF-16, up to 10) and a MAC address of its own.
void identity(uint64_t *seed, uint16_t name[10], uint8_t mac[6]);

// (lock released) A room made, for up to max_nodes consoles, found by those looking with this advert. `key` tells games apart: a room
// is only found by those looking with the same key. False: it couldn't be.
bool host(uint32_t key, int max_nodes, const uint8_t *advert, size_t size);
// What the room says about itself changed (a player joined, the game's own data)
void set_advert(const uint8_t *advert, size_t size);
// (lock released) The room closed
void unhost();

// The rooms of this key heard of lately, at most `max`; calling it is what keeps the looking going (it stops a little after the last
// call).
size_t scan(uint32_t key, Found *out, size_t max);
// (lock released) On to that room's network. *host_addr: where its host is. False: it's gone, or full.
bool join(const Found &room, uint32_t *host_addr);
// (lock released) Off that network
void leave();

// A datagram to an address on the network (any thread). Lost ones are lost.
bool send(uint32_t to, const uint8_t *data, size_t size);

// For the frontend, any thread: how many times the game began to look for others or to wait for them (again after half a minute of
// neither), and what to tell the player then, for some seconds. Two consoles that go different ways never find each other, and nothing
// else would say why.
int began();
const char *began_words();
inline constexpr const char *BY_WIRELESS = "Starting multiplayer over local wireless (LDN)", *BY_NETWORK = "Starting multiplayer over the local network",
                            *NO_WIRELESS = "Local wireless (LDN) can't be used: is flight mode on?";

}  // namespace localplay
