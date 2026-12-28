// Consoles on one link cable, all of them run here: up to four Advances, or two Game Boys. They take turns, a short stretch of time
// each, so that what one sends reaches the others at the right moment. Within a turn none looks at another as it is then, only as it was
// when the turn began, and what they send goes across when it ends: so each may have a processor's core of its own, and whoever runs them
// the same way gets the same, to the bit (session.h does so on several consoles, and only the buttons go between them).
//
// Also what an Advance with no cartridge does: it waits for a program, from another Advance (one cartridge for all) or from a
// GameCube's controller port, whose commands are here too.
#pragma once
#include "gb.h"
#include "gba.h"

namespace gbx {

struct Cable {
    int n = 0;
    Gba *a[4] = {};
    Gb *b[4] = {};
    u64 zero[4] = {};  // each one's own time when the common one was 0
    u64 at = 0;        // the common time, in the machines' unit (16777216 Hz; a Game Boy's: 8388608 Hz)
    u64 moved = 0;     // when one last did something with its port

    void add(Gba *m);
    void add(Gb *m);
    void run(u64 to);
    void clear();
    bool advance() const { return a[0] != nullptr; }
    static constexpr u64 k_gba_frame = 280896, k_gb_frame = 140448;
    u64 frame() const { return advance() ? k_gba_frame : k_gb_frame; }

    // (the machines' side: what one does in a turn that the others are to know)
    struct Act {
        u8 start = 0;           // a transfer begun: 1 several consoles, 2 one's clock
        bool cut = false;       // one it had begun, cut short (before `start`)
        bool fell = false;      // its line fell
        u64 over = 0;           // when the transfer ends, in the common time
        u32 data = 0;           // what it sent
    } act[4];
    u16 seen_lines[4] = {}, seen_cnt[4] = {};  // RCNT and SIOCNT when the turn began

  private:
    u64 stretch() const;
    void turn(int which, int of);
    void across();
    u32 set = 0, known[4][4] = {};  // which thread has run which machine since they were set so
    bool was_alone = true;
    u32 said[4] = {};  // what went across last, among Advances
    friend struct Crew;
};
// How many threads run the machines, this one with them (1: none more); `begin` is called in each new one, for its core and the like
void cable_threads(int n, void (*begin)(int) = nullptr);

// what a game did with its port since somebody looked (port_use): began a transfer; waits for another's clock; took part in one
// with another machine that said something new
enum { PORT_SEND = 1, PORT_LISTEN = 2, PORT_PART = 4 };
bool gba_waits(const Gba &g);  // its port is set for others, with its interrupt on: so games leave it while they look for somebody, or play linked
void gba_run_to(Gba &g, u64 t);  // its own time; frames end on the way (gba_picture)
void gb_run_to(Gb &g, u64 t);

// what a cartridge's clock says, in seconds: the console's, or (linked) the machine's own time from a given moment on
s64 gba_clock(const Gba &g);
s64 gb_clock(const Gb &g);

// ---- the machines' side (gba_mem.cpp, gb.cpp, gba_bios.cpp)
void serial_write(Gba &g, u16 v);              // SIOCNT
void serial_lines(Gba &g, u16 v);              // RCNT
u16 serial_read(Gba &g, u32 a);                // SIOCNT and RCNT
void serial_over(Gba &g);                      // a transfer's time has come
u32 multi_boot(Gba &g, u32 param, u32 mode);   // SWI 0x25
void gb_serial_write(Gb &g, u8 v, u64 now);    // SC
void gb_serial_over(Gb &g);

// ---- a GameCube's controller port (JOY BUS)
int joy_command(Gba &g, const u8 *out, int out_n, u8 *in);  // bytes answered, 0 none
u16 joy_read(Gba &g, u32 a);
void joy_write(Gba &g, u32 a, u16 v);

// ---- no cartridge
void gba_wait_for_program(Gba &g);             // after gba_reset

}  // namespace gbx
