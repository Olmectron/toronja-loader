// Playing linked, with others at this console (its screen divided) or at other ones (cable.h, net.h): every console runs every machine, the same way, and only the buttons cross the
// network, a couple of frames ahead of their use. So a game may use its cable as much as it likes.
//
// The one that made the room keeps the order: it gathers each frame's buttons and tells all. When somebody arrives or leaves, or two
// consoles' machines are found to differ, all stop a moment, each gives its own machine as it is, and go on from there.
// Each needs the cartridge's file of every game in the room (the same game: nothing more). On a room's end each goes on alone.
//
// The other kind of room is a GameCube's (joyport.h): there this console is an Advance on a controller port.
//
// The cable also connects by itself (tend): when the game asks for somebody at its port, the other consoles are listened to for a room of
// the same game, and gone to; with none, one is made, and the game goes on alone meanwhile. Two that made theirs at the same time: one goes
// to the other's. What was linked so is let go when the games don't use it any more.
//
// By the consoles' own local wireless or by the network they are on: one of them, never both (`tend`'s way). The local wireless takes the
// console's Wi-Fi for itself, so it is only on while the game asks; and what it is told takes it from tenths of a second to seconds, so
// that is done on a thread of its own (send_out) and the game goes on.
#pragma once
#include "cable.h"
#include "game.h"
#include "net.h"

#include <atomic>
#include <functional>
#include <set>
#include <thread>

namespace gbx {

// a cartridge's file on this console's card, by its sum (path: what it's called on the other's; most: seconds for the looking)
using FindCart = std::function<std::shared_ptr<Cartridge>(u32 crc, u32 size, const std::string &path, double most)>;

enum { ROOM_ADVANCE = 1, ROOM_GAME_BOY = 2, ROOM_GAMECUBE = 3 };
constexpr u32 k_link_version = 4;  // the machines' timing on a cable too: every console runs all of them, and must get the same
constexpr u32 k_joy_version = 2;   // with a GameCube: each runs its own, so only the messages count

// What a game wants of its port, from what it does with it. An Advance's is plain: while it looks for others it keeps the port set for them,
// its interrupt on. Many Game Boy games leave theirs waiting for another's clock from the start, linked mode or not: that only makes
// them listen (they go to somebody who asks); a transfer they begin is asking.
struct Wants {
    enum { NO, LISTEN, ASK };
    int held = 0, ran = 0, sends = 0;
    double asked = -1e9, heard = -1e9;
    double left = -1e9;                      // it was linked: until then, a port still set for others is enough (the one that led a match has a
                                             // timer's interrupt on instead of the port's, and goes on so when the rest have gone)
    bool joy = false;                        // of a GameCube
    bool tired = false;                      // it was linked, and let go for want of use: sending the same over and over says nothing now
    u32 said = 0;                            // what it sent last
    int spell = 0;                           // when (`ran`) it began to be heard, with no more than a few seconds without since
    void rest() { left = -1e9, tired = true; }
    void forget(double until) { held = 0, asked = heard = -1e9, left = until, tired = false; }  // (it was linked meanwhile: what it wanted before doesn't count)
    void look(Machine &m, double now);       // after each picture's time, with the machine alone
    int now(double t, bool advance) const { return t - asked < (advance ? 3 : 20) ? ASK : t - heard < 60 ? LISTEN : NO; }
    bool of_late() const { return spell > k_beginning; }  // it listens because of something the player did, not from the game's beginning
    static constexpr int k_beginning = 60 * 60;
};

struct Session {
    Session(Game &g, FindCart find, std::string who);
    ~Session();

    // how many play at this console, each with a machine of their own and the same game (their saves: <name>.p2.sav...); 1: no more
    bool split(int n);
    int seats() const { return mine; }
    Machine &seat(int k) { return k ? mates[k - 1] : (Machine &)game; }
    int most() const { return game.advance ? 4 : 2; }

    bool open(int how);                      // Net::WIRELESS or Net::NETWORK
    bool host();
    std::vector<Net::Room> rooms();          // the ones this game can go to
    bool join(const Net::Room &r);
    void leave();                            // the others at a distance; those here go on
    void tend(bool on, int way = Net::NETWORK);  // each picture's time: the cable by itself, if that's on, and by which way
    void bar();                              // the player left: not until the game has asked for nothing for a while, and asks again
    bool looking() const { return !self && net.is_open() && !room_open && hub < 0; }  // the player looked for rooms, and is in none
    void end();                              // all of it: before the game is closed

    enum Now { OUT, WAITING, JOINING, SYNCING, PLAYING };
    Now now() const { return at; }
    bool linked() const { return at >= SYNCING || (at == JOINING && mine > 1); }   // step() instead of the game's own frame
    bool gamecube() const { return joy; }
    int players() const { return n; }
    int place() const { return me; }        // of the first of ours
    bool remote() const { return (joy || hub >= 0 || room_open) && (linked() || !self); }  // (one that waits by itself changes nothing for the player)
    bool by_itself() const { return self; }
    int delay() const { return ahead; }
    // one frame, if everybody's buttons are here. The frames run (0 to 2); sound: of our machine
    int step(const u32 *keys, s16 *pcm, int most, int *samples, bool menu = false);  // keys: one for each at this console; menu: nobody here plays now
    void poll();                             // while not linked: somebody may arrive
    std::string said();                      // something to tell the player, once
    std::string about() const;               // who is there, in a line
    std::string pace() const;                // how the network does, for the log

  private:
    struct Guest {
        int peer = -1;
        std::string who, path;
        u32 crc = 0, size = 0;
        int seats = 1;
        std::vector<std::pair<s64, std::vector<u8>>> state;  // of each of its machines: its clock, and it
        bool have = false, ready = false, gone = false;
        std::deque<std::vector<u16>> keys;
    };
    Game &game;
    FindCart find;
    std::string who, text;
    Net net;
    Now at = OUT;
    bool hosting = false, room_open = false, joy = false, was_exact = false, quiet = false;
    int n = 1, me = 0, hub = -1, mine = 1;
    std::vector<Guest> all;                  // (the host's: itself first)
    std::vector<std::string> names;
    Machine others[4], mates[3];             // the ones at other consoles, by their place (ours there are empty); the rest of ours
    Cable cable;
    u32 epoch = 0, ran = 0, sent = 0;
    int ahead = 2, late = 0;                 // (late: how many times of late the others' buttons weren't here in time)
    bool gap = false, eased = false;         // they aren't now; the last change was to fewer frames
    double ran_at = 0, late_since = 0, began = 0, calm = 20, changed = 0;
    std::deque<std::vector<u16>> frames;     // everybody's buttons, of the frames to run
    std::deque<std::pair<u32, u64>> sums;    // ours, of late
    std::deque<std::vector<u8>> chunks;      // a GameCube's
    u64 zero = 0;
    bool giving = false;                     // our cartridge's file, to a GameCube's console that hasn't got it
    u32 given = 0, told = 0;

    // by itself
    Wants wants;
    u32 id = 0;                              // this console's, among those that do the same
    bool self = false, barred = false;       // the network was opened so; not now
    double idle_from = -1e9, next = 0, looked = -1, waiting_from = 0, told_at = -1e9;
    std::map<u32, double> refused;           // rooms that are no use, until when
    u32 going = 0;                           // the one it is going to
    u32 unused = 0;                          // frames since the games last used the cable
    bool exchanged = false;
    bool loose = false;                      // the room made itself: it is let go when it isn't used
    bool busy = false, shy = false;          // no more come by themselves; it only goes when the game asks, not when it just waits
    double linked_at = 0;                    // when the last one came
    double started = -1e9, sorry = -1e9;     // when the game last asked (after half a minute without, the player is told); and was told that it can't be
    int started_by = 0;                      // which way was told
    bool denied = false;                     // the last word was that it can't be
    int lacking = -1;                        // the player whose file isn't here
    std::shared_ptr<Cartridge> kept;         // the last file found for another
    std::set<std::pair<u32, u32>> missing;   // the ones that weren't

    // what takes the local wireless its time: `f` on a thread of its own, and then, back in tend, `then` with its answer. Nothing else may
    // touch `net` meanwhile
    std::function<int()> out_f;
    std::thread out;
    std::atomic<bool> out_back{true};
    int out_n = 0;
    std::function<void(int)> out_then;
    void send_out(bool slow, std::function<int()> f, std::function<void(int)> then);
    bool away();                             // it isn't back yet
    void settle();                           // wait for it
    bool slow() const { return self && mine < 2 && net.way() == Net::WIRELESS; }  // (by hand the player is told to wait)

    bool no_cartridge() const { return game.cart && game.cart->size == 1024; }
    std::shared_ptr<Cartridge> cart_of(u32 crc, u32 size, const std::string &path);
    bool fits(const Net::Room &r, int want) const;
    void unroom();
    void no_room();
    void use_of_cable();
    u32 unused_most() const;
    bool let_go() const { return self && loose && unused + 300 > unused_most(); }  // (the others' consoles do so at the same frame: which of them says it first is chance)
    bool ours(int i) const { return i >= me && i < me + mine; }
    Machine &machine(int i) { return ours(i) ? seat(i - me) : others[i]; }
    int total() const;
    void outside();
    void joined(const Net::Room &r, int peer);
    void over(const std::string &why);
    std::string mate_save(int k) const;
    void flush_mates(bool now);
    Net::Room room() const;
    void say(const std::string &t) { text = t; }
    void messages();
    void sync();
    void give_state(u32 e);
    void start_if_all();
    bool begin(Take &t);
    void unlink();
    void give(Put &p);
    void run_frame(const std::vector<u16> &k, s16 *pcm, int most, int *samples);
    void take_keys();
    void give_cart();
    int run_chunk(s16 *pcm, int most, int *samples);
    void check(u32 frame, u64 sum);
};

// what the two sides of a room say to each other
enum : u8 {
    M_HELLO = 1,   // version, kind, how many, who, crc, size, path
    M_NO,          // why not
    M_SYNC,        // epoch: stop, and give your machine
    M_STATE,       // epoch, then of each at that console: clock, state
    M_START,       // epoch, n, your place, then of each: who, crc, size, path, clock, state
    M_READY,       // epoch
    M_GO,          // epoch
    M_KEYS,        // epoch, buttons of the next frame, of each there
    M_FRAME,       // epoch, everybody's
    M_SUM,         // epoch, frame, sum of all the machines
    M_CHUNK,       // a GameCube's: buttons, end, commands (time, bytes)...; and now and then the machine's sum
    M_BAD,         // the machine differs: say how it is
    M_WANT,        // a GameCube's: it hasn't got the cartridge's file
    M_CART,        // from where, and a piece of it
};

}  // namespace gbx
