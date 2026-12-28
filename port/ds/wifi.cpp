// The DS's wireless chip, from the public descriptions of its registers: its timers, its beacons, the frames it sends and the ones it
// hears, and the command a room's DS sends to the others with their answers after it, which the chip does by itself. The air is other
// consoles' (wifi_link.h); with none, the registers and the memory still answer as the real ones do, so the games' driver passes its own
// test of them and a game that looks for others (some do on their title screen) finds nobody and goes on.
//
// The answers of a command come microseconds after it on a DS. Here they take the network's milliseconds, so time stands still for the
// room's DS until they are here (link::reply), and the others keep in step with it: each frame says at what time of the room's it was
// sent, and they hear it at that time of theirs, never past what the room's DS has told of its own (keep_step).
//
// Two things keep it from standing still at every command. An answer is sent as soon as the game has it ready (early_answer), which is
// before the command comes. And commands come at an even pace, one a picture: the room's DS tells the others that it says nothing until
// the next one is due (quiet_for), so they needn't stop and ask how far it is, and get to their answer in time.
//
// Two DSs at this console (wifi_here.h) have one time, and hear each frame at the very moment it was sent: in_step_here.
#include "wifi_link.h"

#include <algorithm>
#include <deque>
#ifdef DS_NET
#include <chrono>
#include <stdlib.h>
#include <thread>
#endif
#include <string.h>

namespace ds {
namespace {
using link::Packet;
constexpr double k_hz = 33513982.0;
constexpr u64 cycles_of(u64 us) { return us * 33513982ull / 1000000ull; }
constexpr u64 us_of(u64 cycles) { return cycles / 33513982ull * 1000000ull + cycles % 33513982ull * 1000000ull / 33513982ull; }
constexpr u64 k_frame = 263 * 2130;  // a picture's cycles
constexpr u64 k_step = 256;          // how often the chip is looked at, in cycles (7.6 us)
constexpr u64 k_rest = 8 * 2130;     // and while the game has it switched off, as most leave it after their start (0.5 ms)
constexpr u32 k_preamble = 96;
// How far a DS may be ahead of the one whose room it is in, both at this console: a frame's preamble, which nothing is heard before the end of,
// less two looks at the chip
constexpr u64 k_ahead_here = cycles_of(k_preamble) - 2 * k_step;
constexpr u64 k_behind_here = cycles_of(400);  // and if it was, how far behind before it goes on: not a wait at every look

enum Slot { LOC1, CMD, LOC2, LOC3, BEACON, ANSWER };  // (the first four: their bits in TXREQ)
struct Chip {
    u64 us_seen = 0;       // the microseconds counted so far (of Ds::sys_cycles)
    u64 count = 0;         // US_COUNT
    u64 compare = ~0ull << 10;
    bool beacon_held = false;  // no beacon event until the compare matches
    bool pre_done = false;
    u32 tens = 0;          // microseconds towards CMD_COUNT's next ten
    u64 wake_at = 0;       // the radio asked on (0: not)
    // sending
    struct {
        bool on = false;
        int slot = 0, phase = 0;
        u64 at = 0;        // when this phase ends
        u32 addr = 0, len = 0, rate = 0x14;
        bool ok = true;
        u64 stamp = 0;     // CMD: when it was sent
        u16 wanted = 0, had = 0;  // CMD: whose answers, and the ones that came
        u64 used = 0;             // and which they were (Packet::took)
        u16 reply_us = 0;
        int aid = 0;
    } tx;
    bool beacon_due = false;
    // hearing
    struct Due {
        u64 at;
        Packet p;
    };
    std::deque<Due> due;
    struct {
        bool on = false;
        int phase = 0;
        u64 at = 0;
        Packet p;
    } rx;
    // keeping step with the room's DS
    bool stepping = false;
    s64 offset = 0;        // its time to this one's
    u64 gate = 0;          // as far as this one may go
    u64 told_at = 0;       // the room's: the last time told to the others
    u64 looked_at = 0, not_mine_since = 0;
    int told_quiet = 0;    // how many times since the last command's end, with nothing to be said before the next
    u64 cmd_at = 0, cmd_gap = 0;  // the last command, and how long after the one before
    int cmd_even = 0;      // how many came at that same pace
    // the answers' numbers (1 to 15, and round again): the last given, the one in TXBUF_REPLY1, the one to the last command (0: none)
    u8 made = 0, ready = 0, on_air = 0;
    u8 refused[6] = {};    // a room that couldn't be entered
    u64 refused_at = 0;
#ifdef DS_NET
    std::vector<u8> told_early;
#endif
    u32 n_tx = 0, n_rx = 0, n_cmd = 0, n_lost = 0, n_dropped = 0, n_changed = 0;  // for the log
} w;

u16 &reg(Ds &d, u32 r) { return d.wifi_io[r / 2]; }
u16 &ram(Ds &d, u32 o) { return d.wifi_ram[(o & 0x1fff) / 2]; }
u8 ram8(Ds &d, u32 o) { return (u8)(ram(d, o) >> (o & 1) * 8); }
u16 get16(const std::vector<u8> &f, u32 o) { return o + 2 <= f.size() ? (u16)(f[o] | f[o + 1] << 8) : 0; }
void put16(std::vector<u8> &f, u32 o, u16 v) {
    if (o + 2 <= f.size()) f[o] = (u8)v, f[o + 1] = (u8)(v >> 8);
}
bool powered(Ds &d) { return (reg(d, 0x004) & 1) && !(reg(d, 0x03c) & 0x200) && !(reg(d, 0x036) & 1); }
bool hears(Ds &d) { return (reg(d, 0x004) & 1) && !(reg(d, 0x036) & 1) && (reg(d, 0x030) & 0x8000) && reg(d, 0x0d0); }
void mac_at(Ds &d, u32 r, u8 *m) {
    for (int i = 0; i < 6; i++) m[i] = (u8)(reg(d, r + (i & ~1)) >> (i & 1) * 8);
}
// this DS's number in the room (0: none yet). The driver sets the low one to 0 for moments, not to answer a command just then
int number(Ds &d) { return reg(d, 0x028) ? reg(d, 0x028) & 15 : reg(d, 0x02a) & 15; }
u32 airtime(u32 bytes, u32 rate) { return bytes * (rate == 0x14 ? 4 : 8); }

// the bits that can be written of the registers that don't keep them all
u16 kept(u32 r) {
    switch (r) {
    case 0x006: return 0x003f;
    case 0x02a: return 0x07ff;
    case 0x028: return 0x000f;
    case 0x030: return 0xff0e;
    case 0x056: case 0x05a: return 0x0ffe;
    case 0x058: case 0x062: case 0x068: case 0x074: return 0x1ffe;
    case 0x05c: case 0x064: case 0x06c: case 0x130: return 0x0fff;
    case 0x08c: return 0x03ff;
    case 0x0e8: case 0x0ea: case 0x0ee: return 0x0001;
    case 0x132: return 0x8fff;
    default: return 0xffff;
    }
}
// the baseband's registers that are read only: their fixed values (-1: not one of them)
int bb_fixed(u32 r) {
    if (r == 0x00) return 0x6d;
    if (r == 0x5d) return 0x01;
    if (r == 0x64) return 0xff;
    if ((r >= 0x0d && r <= 0x12) || (r >= 0x16 && r <= 0x1a) || r == 0x27 || r == 0x4d || (r >= 0x5e && r <= 0x61) || r == 0x66 || r >= 0x69) return 0;
    return -1;
}

void irq(Ds &d, int bit) {
    const bool was = reg(d, 0x010) & reg(d, 0x012);
    reg(d, 0x010) |= (u16)(1u << bit);
    if (!was && (reg(d, 0x010) & reg(d, 0x012))) raise_irq(d.c7, 24);
}

void sleep(Ds &d) { reg(d, 0x034) = 2, reg(d, 0x03c) = (u16)((reg(d, 0x03c) & 3) | 0x200); }

// ---------------------------------------------------------------- the timers
void beacon_event(Ds &d, bool forced) {
    if (!forced) reg(d, 0x11c) = reg(d, 0x08c);
    w.pre_done = false;
    if (!(reg(d, 0x0ea) & 1)) return;
    reg(d, 0x134) = 0xffff;
    reg(d, 0x0b0) &= 0xfff2;
    if (reg(d, 0x080) & 0x8000) w.beacon_due = true;
    if (!(reg(d, 0x088) & 0xff)) reg(d, 0x088) = reg(d, 0x08e) & 0xff;
    if (reg(d, 0x088)) reg(d, 0x088)--;
    irq(d, 14);
}

void count_on(Ds &d, u64 us) {  // that many microseconds more
    const u64 before = w.count;
    if (reg(d, 0x0e8) & 1) {
        w.count += us;
        for (u64 ms = (w.count >> 10) - (before >> 10); ms; ms--) {
            if (reg(d, 0x11c) && --reg(d, 0x11c) == 0) {
                if (w.beacon_held) reg(d, 0x11c) = reg(d, 0x08c), w.pre_done = false;
                else beacon_event(d, false);
            }
            if (reg(d, 0x134) && --reg(d, 0x134) == 0) {
                irq(d, 13);
                if (!(reg(d, 0x038) & 2)) sleep(d);
            }
        }
        if ((reg(d, 0x0ea) & 1) && before < w.compare && w.count >= w.compare) w.beacon_held = false, beacon_event(d, false);
        if ((reg(d, 0x0ea) & 1) && !w.pre_done && reg(d, 0x11c) && !w.beacon_held && reg(d, 0x11c) * 1024u - (u32)(w.count & 1023) <= reg(d, 0x110)) {
            w.pre_done = true;
            irq(d, 15);
            if ((reg(d, 0x038) & 1) && (reg(d, 0x03c) & 0x200)) reg(d, 0x03c) &= (u16)~0x300;
        }
    }
    if (reg(d, 0x10c)) reg(d, 0x10c) = (u16)(reg(d, 0x10c) > us ? reg(d, 0x10c) - us : 0);
    if (reg(d, 0x0ee) & 1) {
        w.tens += (u32)us;
        const u32 t = w.tens / 10;
        w.tens %= 10;
        if (reg(d, 0x118)) reg(d, 0x118) = (u16)(reg(d, 0x118) > t ? reg(d, 0x118) - t : 0);
    }
}

// ---------------------------------------------------------------- hearing
bool same_mac(const u8 *a, const u8 *b) { return !memcmp(a, b, 6); }
bool is_command(const std::vector<u8> &f) { return (get16(f, 0) & 0xe7ff) == 0x0228; }

// how the chip marks a frame it takes; 0: it doesn't
u16 taken_as(Ds &d, const std::vector<u8> &f) {
    if (f.size() < 10) return 0;
    const u16 fc = get16(f, 0) & 0xe7ff;
    const int type = fc >> 2 & 3, sub = fc >> 4 & 15;
    u8 self[6], bss[6];
    mac_at(d, 0x018, self), mac_at(d, 0x020, bss);
    const u32 at = type == 0 ? 16 : (fc >> 8 & 3) == 1 ? 4 : (fc >> 8 & 3) == 2 ? 10 : 16;  // where the room's address is in it
    const bool ours = f.size() >= at + 6 && same_mac(&f[at], bss);
    if (f[4] & 1) {
        if (!ours && !(reg(d, 0x0d0) & 1)) return 0;
    } else if (!same_mac(&f[4], self)) {
        return 0;
    }
    u16 kind;
    if (type == 0) kind = sub == 8 ? 0x11 : 0x10;
    else if (type == 1) kind = 0x15;
    else if (fc == 0x0228) kind = 0x1c;
    else if (fc == 0x0218) kind = 0x1d;
    else if (fc == 0x0118) kind = 0x1e;
    else if (fc == 0x0158 || f.size() <= 24) kind = 0x1f;
    else kind = 0x18;
    if (kind == 0x1f && !(reg(d, 0x0d0) & 0x100)) return 0;
    return (u16)(kind | (ours ? 0x8000 : 0));
}

// a frame into the ring of the chip's memory the driver reads from
void store(Ds &d, const Packet &p, u16 flags) {
    const u32 begin = reg(d, 0x050) & 0x1ffe, end = reg(d, 0x052) & 0x1ffe;
    if (end <= begin) return;
    const u32 size = end - begin, need = (12 + (u32)p.frame.size() + 3) & ~3u;
    u32 at = reg(d, 0x054) * 2u;
    const u32 read = reg(d, 0x05a) * 2u, used = (at + size - read) % size;
    if (at < begin || at >= end) at = begin;
    if (used + need >= size) {  // (full)
        reg(d, 0x1b4)++;
        w.n_dropped++;
        return;
    }
    auto put = [&](u16 v) {
        ram(d, at) = v;
        at += 2;
        if (at >= end) at = begin;
    };
    put(flags), put(0x0040), put(0), put(p.rate), put((u16)p.frame.size()), put(0x6060);
    for (u32 i = 0; i < need - 12; i += 2) put(i < p.frame.size() ? (u16)(p.frame[i] | (i + 1 < p.frame.size() ? p.frame[i + 1] << 8 : 0)) : 0);
    reg(d, 0x054) = (u16)(at / 2);
    reg(d, 0x1b6) += 0x100;
    reg(d, 0x1c4)++;
    w.n_rx++;
    if (d.log_level > 1)
        log("[wifi] %llu (%llu) heard %04x, %zu bytes, as %04x\n", (unsigned long long)us_of(d.sys_cycles), (unsigned long long)us_of(p.at), get16(p.frame, 0), p.frame.size(), flags);
}

void answer(Ds &d, const Packet &command, u64 at);

// A command's acknowledgement tells each DS whether its answer came. This one's was sent before it was asked for, and if the game put
// another in its place too late for the room's DS to have that one, it hears that its answer was lost, as it was, and sends it again
void acknowledged(Ds &d, Packet &p) {
    const int aid = number(d);
    const u8 used = p.took >> aid * 4 & 15;
    if (aid && used && w.on_air && used != w.on_air) put16(p.frame, 26, (u16)(get16(p.frame, 26) | 1u << aid)), w.n_changed++;
    w.on_air = 0;
}

void rx_start(Ds &d, Packet &&p, u64 now) {  // (now: when its preamble began)
    w.rx.on = true, w.rx.phase = 0, w.rx.at = now + cycles_of(k_preamble), w.rx.p = std::move(p);
}
void rx_run(Ds &d, u64 now) {
    if (!w.rx.on || now < w.rx.at) return;
    if (w.rx.phase == 0) {
        w.rx.phase = 1, w.rx.at += cycles_of(airtime((u32)w.rx.p.frame.size() + 4, w.rx.p.rate));
        reg(d, 0x268) = reg(d, 0x054);
        irq(d, 6);
        return;
    }
    w.rx.on = false;
    if ((get16(w.rx.p.frame, 0) & 0xe7ff) == 0x0218) acknowledged(d, w.rx.p);
    if (const u16 as = taken_as(d, w.rx.p.frame)) {
        store(d, w.rx.p, as);
        if (as != 0x1f && (as & 0x1f) == 0x1c) answer(d, w.rx.p, now);
        irq(d, 0);
    }
}

// the answer in the chip's memory, as it goes out
void answer_at(Ds &d, u16 ready, Packet &p, u32 *len) {
    const u32 at = (ready & 0xfff) * 2;
    p.rate = ram8(d, at + 8) == 0x14 ? 0x14 : 0x0a;
    *len = ram(d, at + 10) & 0x3fff;
    put16(p.frame, 0, 0);
    for (u32 i = 0; i + 4 < *len && i < 2348; i++) p.frame.push_back(ram8(d, at + 12 + i));
    if (p.frame.size() >= 24) put16(p.frame, 22, (u16)(reg(d, 0x210) << 4));
}
// the game has its next answer ready: to the room's DS at once, for it to have it when it asks
void early_answer(Ds &d) {
    const u16 ready = reg(d, 0x094);
    const int aid = number(d);  // (the driver has the low one at 0 just now)
    w.ready = 0;
    if (!(ready & 0x8000)) return;
    w.ready = w.made = (u8)(w.made % 15 + 1);
    if (!w.stepping || !aid) return;
    Packet p;
    u32 len;
    p.kind = link::READY, p.aid = (u8)aid, p.at = (u64)((s64)d.sys_cycles - w.offset), p.took = w.ready;
    answer_at(d, ready, p, &len);
    if (p.frame.size() >= 24) link::send(p);
#ifdef DS_NET
    w.told_early = p.frame;
#endif
}

// (the room's DS waits for an answer: it is told there is none, for it to go on at once)
void no_answer(Ds &d, const Packet &command) {
    const int aid = number(d);
    if (!aid || !(get16(command.frame, 26) >> aid & 1) || (command.took >> aid * 4 & 15)) return;
    if (d.log_level > 1) log("[wifi] %llu no answer: number %04x\n", (unsigned long long)us_of(d.sys_cycles), reg(d, 0x028));
    Packet none;
    none.kind = link::REPLY, none.aid = (u8)aid, none.at = command.at;
    link::send(none);
}

// a command was heard: the answer made ready before it goes out, the next one takes its place, and the chip sends it in its turn
void answer(Ds &d, const Packet &command, u64 now) {
    const int aid = reg(d, 0x028) & 15;
    if (!aid) return no_answer(d, command);
    const u16 each = get16(command.frame, 24), who = get16(command.frame, 26);
    if (!(who >> aid & 1)) return;  // (not asked: what is ready stays for when it is)
    const u8 number = w.ready;
    const bool there = number && (command.took >> aid * 4 & 15) == number;  // (the room's DS has it)
    const u16 old = reg(d, 0x098);
    if (old & 0x8000) ram(d, (old & 0xfff) * 2) = (u16)((ram(d, (old & 0xfff) * 2) & 0xff) << 8 | 1);
    const u16 ready = reg(d, 0x094);
    reg(d, 0x098) = ready, reg(d, 0x094) = 0, w.ready = 0, w.on_air = number;
    u8 self[6], bss[6];
    mac_at(d, 0x018, self), mac_at(d, 0x020, bss);
    Packet p;
    p.kind = link::REPLY, p.aid = (u8)aid, p.at = command.at, p.took = number;
    const u32 at = (ready & 0xfff) * 2;
    u32 len = 0;
    if (ready & 0x8000) {
        const u8 tries = ram8(d, at + 4);
        ram(d, at + 4) = tries < 255 ? tries + 1 : 255;
        answer_at(d, ready, p, &len);
#ifdef DS_NET  // (a test: is it what was sent before? But for its number in the row)
        if (there) {
            std::vector<u8> was = w.told_early;
            if (was.size() >= 24 && p.frame.size() >= 24) was[22] = p.frame[22], was[23] = p.frame[23];
            static u32 n, other;
            n++, other += was != p.frame;
            if (n % 100 == 0) log("[wifi] of %u answers sent before, %u were changed after\n", n, other);
        }
#endif
        reg(d, 0x210) = (reg(d, 0x210) + 1) & 0xfff;
    }
    if (p.frame.size() < 24) {  // (nothing was ready: an empty one)
        static const u8 k_to[6] = {0x03, 0x09, 0xbf, 0x00, 0x00, 0x10};
        p.frame.assign(24, 0);
        p.frame[0] = 0x58, p.frame[1] = 0x01;
        memcpy(&p.frame[4], bss, 6), memcpy(&p.frame[10], self, 6), memcpy(&p.frame[16], k_to, 6);
        len = 28;
    }
    if (d.log_level > 1)
        log("[wifi] %llu answers %zu bytes (%04x), who %04x\n", (unsigned long long)us_of(d.sys_cycles), p.frame.size(), ready, who);
    if (!there) link::send(p);
    int turn = 0;
    for (int i = 1; i < aid; i++) turn += who >> i & 1;
    w.tx.on = true, w.tx.slot = ANSWER, w.tx.phase = 0, w.tx.len = len, w.tx.rate = p.rate, w.tx.addr = at;
    w.tx.at = now + cycles_of(16 + turn * (10u + each) + k_preamble);
}

// ---------------------------------------------------------------- sending
// the frame at an address of the chip's memory (its 12-byte header first), as it goes out
std::vector<u8> frame_at(Ds &d, u32 addr, u32 *len, u32 *rate) {
    *len = ram(d, addr + 10) & 0x3fff, *rate = ram8(d, addr + 8) == 0x14 ? 0x14 : 0x0a;
    std::vector<u8> f;
    for (u32 i = 0; i + 4 < *len && i < 2348; i++) f.push_back(ram8(d, addr + 12 + i));
    return f;
}

u16 &slot_reg(Ds &d, int slot) {
    static const u16 k[] = {0x0a0, 0x090, 0x0a4, 0x0a8, 0x080};
    return reg(d, k[slot]);
}

// The room's DS: for how long it will say nothing, from now on, with nothing being sent. Until its next beacon, which is due at a known
// time; and until the next command, when the last ones came at an even pace. (A command before that is heard late, no worse)
u32 quiet_for(Ds &d, u64 now) {
    constexpr u32 k_early = 300;  // microseconds
    const u64 next = w.cmd_at + w.cmd_gap;
    if (w.cmd_even < 8 || next <= now + cycles_of(k_early) || w.beacon_due) return 0;
    u64 us = us_of(next - now) - k_early;
    if ((reg(d, 0x0e8) & 1) && (reg(d, 0x0ea) & 1)) {
        if (const u32 ms = reg(d, 0x11c)) us = std::min(us, (u64)ms * 1024 - (w.count & 1023));
        if (w.compare > w.count) us = std::min(us, w.compare - w.count);
    }
    return (u32)cycles_of(us);
}

void tx_start(Ds &d, int slot, u64 now) {
    auto &t = w.tx;
    const u16 r = slot_reg(d, slot);
    t = {};
    t.on = true, t.slot = slot, t.addr = (r & 0xfff) * 2u;
    const u8 no_number = ram8(d, t.addr + 4);
    if (slot == BEACON || slot == CMD || (!(r & 0x2000) && !no_number)) {
        if (!(reg(d, 0x194) & 4)) ram(d, t.addr + 12 + 22) = (u16)(reg(d, 0x210) << 4);
        reg(d, 0x210) = (reg(d, 0x210) + 1) & 0xfff;
    }
    Packet p;
    p.frame = frame_at(d, t.addr, &t.len, &t.rate);
    p.rate = (u8)t.rate, p.at = now;
    t.at = now + cycles_of(k_preamble);
    t.stamp = now;
    w.n_tx++;
    if (d.log_level > 1)
        log("[wifi] %llu sends %04x from slot %d, %zu bytes\n", (unsigned long long)us_of(d.sys_cycles), get16(p.frame, 0), slot, p.frame.size());
    if (p.frame.size() < 10) return;
    if (slot == BEACON) {
        if (p.frame.size() >= 36) {
            const u64 us = w.count;
            memcpy(&p.frame[24], &us, 8);
            const u32 tim = 24 + (reg(d, 0x084) & 0xff);
            if (tim < p.frame.size()) p.frame[tim] = (u8)reg(d, 0x088);
            link::beacon(p.frame, us);
        }
    } else if (slot == CMD) {
        t.wanted = get16(p.frame, 26) & 0xfffe;
        t.reply_us = reg(d, 0x0c4);
        w.n_cmd++;
        const u64 gap = now - w.cmd_at;
        w.cmd_even = gap < cycles_of(40000) && gap + cycles_of(250) > w.cmd_gap && gap < w.cmd_gap + cycles_of(250) ? w.cmd_even + 1 : 0;
        p.took = link::ready(t.wanted, w.cmd_at);
        w.cmd_at = now, w.cmd_gap = gap;
        int n = 0;  // (nothing more until every answer has had its turn)
        for (int i = 1; i < 16; i++) n += t.wanted >> i & 1;
        p.ahead = (u32)cycles_of(k_preamble + airtime(t.len, t.rate) + 16 + n * (10u + t.reply_us));
    } else if (!(p.frame[4] & 1)) {  // to one DS alone: it says it got it, if it is there
        u8 room[6];
        t.ok = link::joined(room) ? same_mac(room, &p.frame[4]) : link::known(&p.frame[4]);
    }
    link::send(p);
}

void tx_done(Ds &d, u16 stat) {
    reg(d, 0x0b8) = stat;
    irq(d, 1);
}

// the acknowledgement after a command's answers: the chip's own
void send_ack(Ds &d, u64 now) {
    static const u8 k_to[6] = {0x03, 0x09, 0xbf, 0x00, 0x00, 0x03};
    Packet p;
    p.at = now;
    p.frame.assign(28, 0);
    p.frame[0] = 0x18, p.frame[1] = 0x02;
    memcpy(&p.frame[4], k_to, 6);
    mac_at(d, 0x020, &p.frame[10]), mac_at(d, 0x018, &p.frame[16]);
    put16(p.frame, 22, (u16)(reg(d, 0x210) << 4));
    put16(p.frame, 26, (u16)(w.tx.wanted & ~w.tx.had));
    p.took = w.tx.used, p.ahead = quiet_for(d, now);
    w.told_at = now, w.told_quiet = 0;
    reg(d, 0x210) = (reg(d, 0x210) + 1) & 0xfff;
    link::send(p);
}

void tx_run(Ds &d, u64 now) {
    auto &t = w.tx;
    if (!t.on) {
        if (w.rx.on || !(reg(d, 0x004) & 1) || (reg(d, 0x036) & 1)) return;
        const u16 asked = reg(d, 0x0b0);
        if (w.beacon_due) return w.beacon_due = false, tx_start(d, BEACON, now);
        if ((asked & 2) && (reg(d, 0x090) & 0x8000) && reg(d, 0x118)) return tx_start(d, CMD, now);
        if ((asked & 8) && (reg(d, 0x0a8) & 0x8000)) return tx_start(d, LOC3, now);
        if ((asked & 4) && (reg(d, 0x0a4) & 0x8000)) return tx_start(d, LOC2, now);
        if ((asked & 1) && (reg(d, 0x0a0) & 0x8000)) return tx_start(d, LOC1, now);
        return;
    }
    if (now < t.at) return;
    if (t.phase == 0) {  // the preamble is over, the frame begins
        t.phase = 1, t.at += cycles_of(airtime(t.len, t.rate));
        reg(d, 0x268) = (u16)(t.addr / 2 + 6);
        irq(d, 7);
        return;
    }
    if (t.slot == ANSWER) {
        t.on = false;
        if (reg(d, 0x008) & 0x1000) tx_done(d, 0x0401);
        return;
    }
    if (t.slot == BEACON) {
        t.on = false;
        ram(d, t.addr) = 1;
        if (reg(d, 0x008) & 0x8000) tx_done(d, 0x0301);
        return;
    }
    if (t.slot != CMD) {
        if (t.phase == 1) {  // the other's word that it came, or the tries without it
            t.phase = 2;
            t.at += cycles_of(t.ok ? 10 + k_preamble + 56 : 8 * (300 + airtime(t.len, t.rate)));
            return;
        }
        t.on = false;
        u16 &r = slot_reg(d, t.slot);
        const u16 seven = r & 0x1000 ? 0x0700 : 0, which = t.slot == LOC1 ? 0 : t.slot == LOC2 ? 0x1000 : 0x2000;
        r &= 0x7fff;
        ram(d, t.addr) = t.ok ? 1 : 3;
        ram(d, t.addr + 4) &= 0x00ff;
        if (!t.ok) reg(d, 0x1c0)++, irq(d, 3);
        tx_done(d, (u16)((t.ok ? 1 : 3) | seven | which));
        return;
    }
    // a command: its answers one after another, each in its turn, then the acknowledgement
    if (t.phase == 1) {
        if (reg(d, 0x008) & 0x4000) tx_done(d, 0x0800);
        t.phase = 2, t.aid = 0, t.at += cycles_of(16);
        return;
    }
    if (t.phase == 2) {
        if (w.rx.on) return;  // (the last one's still coming in)
        do t.aid++;
        while (t.aid < 16 && !(t.wanted >> t.aid & 1));
        if (t.aid < 16) {
            Packet p;
            const int got = link::reply(t.stamp, t.aid, p, now);
            if (got == 2) return (void)t.aid--;  // (asked again at the next look)
            if (got && !p.frame.empty()) {
                t.had |= (u16)(1u << t.aid), t.used |= (p.took & 15) << t.aid * 4;
                rx_start(d, std::move(p), now);
            } else {
                u16 &lost = reg(d, 0x1d0 + (t.aid & ~1));
                lost = (u16)(lost + (t.aid & 1 ? 0x100 : 1));
                w.n_lost++;
                if (d.log_level > 1) log("[wifi] %llu no answer from %d\n", (unsigned long long)us_of(now), t.aid);
            }
            t.at = std::max(t.at, now) + cycles_of(10 + t.reply_us);
            return;
        }
        send_ack(d, now);
        t.phase = 3, t.at = now + cycles_of(k_preamble);
        return;
    }
    if (t.phase == 3) {
        t.phase = 4, t.at += cycles_of(airtime(32, 0x14));
        reg(d, 0x268) = 0x0fc0;
        irq(d, 7);
        return;
    }
    t.on = false;
    const bool all = t.had == t.wanted;
    if (reg(d, 0x008) & 0x2000) tx_done(d, 0x0b01);
    reg(d, 0x090) &= 0x7fff;
    ram(d, t.addr) = all ? 1 : 5;
    ram(d, t.addr + 2) = (u16)(t.wanted & ~t.had);
    irq(d, 12);
}

// ---------------------------------------------------------------- the others
// (a DS in a room never waits with a command still to be heard: the room's DS is itself waiting for the answer to it)
bool to_answer() {
    if (w.rx.on && is_command(w.rx.p.frame)) return true;
    for (const Chip::Due &q : w.due)
        if (is_command(q.p.frame)) return true;
    return false;
}

// The other DS is at this console: this one tells how far it is, takes what came, and waits if it is in the other's room and well ahead of it.
// (How far the other is is read first: what it sent until then is here)
void in_step_here(u64 now, bool in_room) {
    dshere::told(link::k_seat, now);
    for (;;) {
        const u64 room = in_room ? dshere::room_time(link::k_seat) : ~0ull;
        Packet p;
        while (link::next(p))
            if (p.kind == link::FRAME) w.due.push_back({p.at, std::move(p)});
        if (room == ~0ull || now < room + k_ahead_here || to_answer()) return;
        dshere::wait_room(link::k_seat, now + k_behind_here);
    }
}

// The room this DS is getting into, or is in; what came from it, put at its time; and the wait for it when this one is ahead
void keep_step(Ds &d, u64 now) {
    if (!link::available()) return;
    u8 self[6], bss[6], room[6];
    mac_at(d, 0x018, self), mac_at(d, 0x020, bss);
    const bool on = (reg(d, 0x004) & 1) && !(reg(d, 0x036) & 1);
    const bool hosts = on && (reg(d, 0x080) & 0x8000) && (reg(d, 0x0e8) & 1) && (reg(d, 0x0ea) & 1);
    const bool in_room = link::joined(room);
    if (now - w.looked_at >= cycles_of(30000)) {  // the slower things
        w.looked_at = now;
        if (hosts) link::want(link::HOST);
        else if (on && (hears(d) || in_room)) link::want(link::LOOK);
        if (on) link::set_self(self, number(d));
        if (in_room) {
            if (same_mac(bss, room)) w.not_mine_since = now;
            else if (now - w.not_mine_since > cycles_of(1500000)) link::leave(), w.stepping = false;
        } else if (!hosts && hears(d)) {
            std::vector<link::Room> rooms;
            link::rooms(rooms);
            for (link::Room &r : rooms) {
                if (same_mac(r.mac, bss) && !(same_mac(r.mac, w.refused) && now - w.refused_at < cycles_of(5000000))) {
                    // (the game has chosen this one: on to its network, however long that takes, before it says anything to it)
                    if (link::join(r.mac)) w.not_mine_since = now, link::set_self(self, 0);
                    else memcpy(w.refused, r.mac, 6), w.refused_at = now;
                    break;
                }
                Packet p;  // the room's beacon, as if it were near
                p.frame = std::move(r.beacon);
                memcpy(&p.frame[24], &r.us, 8);
                if (w.due.size() < 32) w.due.push_back({now, std::move(p)});
            }
        }
    }
    const bool answers = in_room && number(d) && same_mac(bss, room);
    if (!answers) w.stepping = false;
    if (link::here()) {
        w.stepping = answers, w.offset = 0;
        return in_step_here(now, in_room);
    }
    // what has come; for a DS that takes part, at the room's time in its own, a picture of the one with a picture of the other
    auto take = [&] {
        Packet p;
        while (link::next(p)) {
            u64 at = now;
            if (answers) {
                // (it may be as far as it was told, and no command is due before that)
                const s64 behind = (s64)now - (s64)std::max(p.at + w.offset, w.stepping ? std::min(w.gate, now) : 0);
                if (!w.stepping || behind > (s64)cycles_of(4000) || behind < -(s64)cycles_of(60000)) {
                    if (!w.stepping && !(p.kind == link::FRAME && is_command(p.frame))) {
                        if (p.kind == link::FRAME) w.due.push_back({at, std::move(p)});
                        continue;
                    }
                    const u64 turn = (p.at % k_frame + k_frame - now % k_frame) % k_frame;
                    w.offset = (s64)(now + turn) - (s64)p.at;
                    if (!w.stepping) log("[wifi] in step with the room's DS\n");
                    w.stepping = true;
                }
                at = p.at + w.offset;
                w.gate = std::max(at + p.ahead, w.gate > at + cycles_of(60000) ? 0 : w.gate);
            }
            if (p.kind == link::FRAME) w.due.push_back({at, std::move(p)});
        }
    };
    take();
    while (w.stepping && now >= w.gate && !to_answer()) {
        if (!link::net::wait(60)) {  // (gone, or stopped for a while: on without it until it speaks again)
            w.stepping = false;
            log("[wifi] nothing from the room's DS: on without it\n");
            break;
        }
        take();
    }
    // the room's DS tells the others how far it is
    // (twice after a command, should its end be lost; then not while there is nothing to say)
    if (hosts && now - w.told_at >= cycles_of(3000) && link::aids()) {
        const u32 quiet = w.tx.on ? 0 : quiet_for(d, now);
        if (!quiet || w.told_quiet < 2) {
            w.told_at = now, w.told_quiet++;
            Packet p;
            p.kind = link::TIME, p.at = now, p.ahead = quiet;
            link::send(p);
        }
    }
}

void hear(Ds &d, u64 now) {
    if (w.rx.on || w.due.empty() || (w.tx.on && w.tx.slot != ANSWER) || (w.tx.on && w.tx.slot == ANSWER)) return;
    for (size_t i = 0; i < w.due.size(); i++) {
        if (w.due[i].at > now) continue;
        Packet p = std::move(w.due[i].p);
        const u64 at = link::here() ? std::max(w.due[i].at, now - cycles_of(k_preamble)) : now;
        w.due.erase(w.due.begin() + (long)i);
        if (hears(d)) return rx_start(d, std::move(p), at);
        if (is_command(p.frame)) no_answer(d, p);
        w.n_dropped++;
        return;
    }
}
}  // namespace

void wifi_reset(Ds &d) {
    w = {};
    memset(d.wifi_io, 0, sizeof d.wifi_io), memset(d.wifi_ram, 0, sizeof d.wifi_ram), memset(d.wifi_bb, 0, sizeof d.wifi_bb);
    static const u16 k_first[][2] = {{0x02c, 0x0707}, {0x036, 1}, {0x038, 3}, {0x03c, 0x200}, {0x050, 0x4000}, {0x052, 0x4800}, {0x08c, 0x64},
                                     {0x0b0, 0x10}, {0x0bc, 1}, {0x0d0, 0x401}, {0x0d4, 1}, {0x0d8, 4}, {0x0da, 0x602}, {0x0e0, 8}, {0x0ec, 0x3f03},
                                     {0x0ee, 1}, {0x134, 0xffff}};
    for (const auto &r : k_first) reg(d, r[0]) = r[1];
    d.wifi_next = ~0ull;
}

#ifdef DS_NET  // (a test's slower machine: DS_WORK=the milliseconds a frame takes it, from the frame DS_FAST on)
static void work(Ds &d) {
    using namespace std::chrono;
    static const double ms = getenv("DS_WORK") ? atof(getenv("DS_WORK")) : 0;
    static u64 seen;
    static steady_clock::time_point until;
    static const u64 from = getenv("DS_FAST") ? atoi(getenv("DS_FAST")) * k_frame : 0;
    if (!ms || d.sys_cycles < from || d.sys_cycles - seen < 2130) return;  // (a line at a time)
    const auto now = steady_clock::now();
    if (d.sys_cycles - seen < k_frame) until = std::max(until, now - microseconds(300)) + nanoseconds((s64)((double)(d.sys_cycles - seen) / k_frame * ms * 1e6));
    seen = d.sys_cycles;
    while (steady_clock::now() < until) std::this_thread::yield();
}
#endif

// (its turn: Ds::sys_cycles has reached Ds::wifi_next)
void wifi_run(Ds &d) {
#ifdef DS_NET
    work(d);
#endif
    const u64 now = d.sys_cycles, us = us_of(now);
    d.wifi_next = now + k_step;
    if (w.wake_at && now >= w.wake_at) w.wake_at = 0, reg(d, 0x03c) &= (u16)~0x302, irq(d, 11);
    if (us > w.us_seen) count_on(d, us - w.us_seen);
    w.us_seen = us;
    rx_run(d, now);
    tx_run(d, now);
    keep_step(d, now);
    hear(d, now);
    if (!(reg(d, 0x004) & 1) && (reg(d, 0x036) & 1) && !(reg(d, 0x0e8) & 1) && !reg(d, 0x10c) && !reg(d, 0x118) && !w.wake_at && !w.rx.on && !w.tx.on && w.due.empty())
        d.wifi_next = now + k_rest;
}

// The registers that need the chip looked at run it: from the driver's first MODE_RST on, off again when it is put to rest
static void wake_up(Ds &d) {
    if (d.wifi_next != ~0ull) {
        d.wifi_next = std::min(d.wifi_next, d.sys_cycles + k_step);
        return;
    }
    w.us_seen = us_of(d.sys_cycles);
    d.wifi_next = d.sys_cycles;
}

u16 wifi_read(Ds &d, u32 a) {
    const u32 o = a & 0x7ffe;
    if (o >= 0x4000 && o < 0x6000) return d.wifi_ram[(o & 0x1fff) / 2];
    if (o >= 0x2000) return 0xffff;
    u16 *io = d.wifi_io;
    const u32 r = o & 0xffe;
    switch (r) {
    case 0x000: return 0x1440;  // the chip: a DS's (a Lite's: 0xc340)
    case 0x044: {               // random numbers
        const u16 v = io[r / 2] ? io[r / 2] : 0x3ff;
        io[r / 2] = (u16)(((v & 1) ^ ((v << 1) & 0x7fe)) ^ ((v >> 10) & 1));
        return (u16)(v & 0x7ff);
    }
    case 0x060: {  // the memory read a half-word at a time
        const u32 at = io[0x058 / 2] & 0x1ffe;
        u32 next = (at + 2) & 0x1ffe;
        const u32 begin = io[0x050 / 2] & 0x1ffe, end = io[0x052 / 2] & 0x1ffe;
        if (next == end) next = begin;
        if (next == (u32)(io[0x062 / 2] & 0x1ffe)) {
            next += (io[0x064 / 2] & 0xfff) * 2;
            if (next >= end && io[0x064 / 2]) next = next + begin - end;
        }
        io[0x058 / 2] = (u16)(next & 0x1ffe);
        if (io[0x05c / 2] && --io[0x05c / 2] == 0) irq(d, 9);
        return d.wifi_ram[at / 2];
    }
    case 0x098: case 0x054: case 0x210: case 0x268: return io[r / 2];
    case 0x0b0: return (u16)(io[r / 2] | 0x10);
    case 0x0b6: {  // what is still to be sent
        u16 v = 0;
        for (int s = 0; s < 4; s++)
            if ((io[0x0b0 / 2] >> s & 1) && (slot_reg(d, s) & 0x8000)) v |= (u16)(1u << s);
        if (w.beacon_due || (w.tx.on && w.tx.slot == BEACON)) v |= 0x10;
        return v;
    }
    case 0x0f0: case 0x0f2: case 0x0f4: case 0x0f6: return (u16)(w.compare >> (r - 0x0f0) * 8);
    case 0x0f8: case 0x0fa: case 0x0fc: case 0x0fe: return (u16)(w.count >> (r - 0x0f8) * 8);
    case 0x15e: case 0x180: return 0;  // the serial lines: never busy
    case 0x19c: {                      // the radio's pins
        if (!(io[0x004 / 2] & 1)) return 0x0004;
        if (!powered(d)) return 0x0046;
        if (w.tx.on && w.tx.phase < 2) return w.tx.phase ? 0x0046 : 0x0044;
        return w.rx.on ? (w.rx.phase ? 0x0087 : 0x0085) : 0x0084;
    }
    case 0x214:                        // and what it is doing
        if (!(io[0x004 / 2] & 1)) return (io[0x03c / 2] & 0x200) ? 0x0000 : 0x0009;
        if (!powered(d) || !(io[0x030 / 2] & 0x8000)) return 9;
        if (w.tx.on) return w.tx.slot == CMD && w.tx.phase == 2 ? 5 : (w.tx.slot == CMD && w.tx.phase > 2) || w.tx.slot == ANSWER ? 8 : 3;
        return w.rx.on ? 6 : 1;
    // the counts of what went wrong and right: back to nothing once read
    case 0x1b0: case 0x1b2: case 0x1b4: case 0x1b6: case 0x1b8: case 0x1ba: case 0x1bc: case 0x1be: case 0x1c0: case 0x1c4: case 0x1d0:
    case 0x1d2: case 0x1d4: case 0x1d6: case 0x1d8: case 0x1da: case 0x1dc: case 0x1de: {
        const u16 v = io[r / 2];
        io[r / 2] = 0;
        return v;
    }
    default: return io[r / 2];
    }
}

void wifi_write(Ds &d, u32 a, u16 v, u16 mask) {
    const u32 o = a & 0x7ffe;
    if (o >= 0x4000 && o < 0x6000) {
        u16 &m = d.wifi_ram[(o & 0x1fff) / 2];
        m = (u16)((m & ~mask) | (v & mask));
        return;
    }
    if (o >= 0x2000) return;
    u16 *io = d.wifi_io;
    const u32 r = o & 0xffe;
    u16 &q = io[r / 2];
    const u16 nv = (u16)((q & ~mask) | (v & mask));
    switch (r) {
    case 0x000: case 0x054: case 0x098: case 0x0b0: case 0x0b6: case 0x0b8: case 0x15c: case 0x15e: case 0x180: case 0x19c: case 0x210:
    case 0x214: case 0x268: return;
    case 0x010: q &= (u16)~(v & mask); return;  // IF: acknowledged
    case 0x012: {
        const bool was = io[0x010 / 2] & q;
        q = nv;
        if (!was && (io[0x010 / 2] & q)) raise_irq(d.c7, 24);
        return;
    }
    case 0x21c:  // IF set by hand
        for (int i = 0; i < 16; i++)
            if ((v & mask) >> i & 1) irq(d, i);
        return;
    case 0x004: {  // MODE_RST
        const u16 old = q;
        q = nv & 0x9fff;
        if (!(old & 1) && (nv & 1)) io[0x034 / 2] = 2, io[0x27c / 2] = 5, wake_up(d);
        if ((old & 1) && !(nv & 1)) io[0x27c / 2] = 10;
        if (nv & 0x2000) io[0x054 / 2] = io[0x056 / 2] = io[0x0c0 / 2] = io[0x0c4 / 2] = io[0x1a4 / 2] = 0, io[0x278 / 2] = 0xf;
        if (nv & 0x4000) {
            for (u32 z : {0x006, 0x008, 0x00a, 0x018, 0x01a, 0x01c, 0x020, 0x022, 0x024, 0x028, 0x02a, 0x02e, 0x084, 0x194, 0x198}) io[z / 2] = 0;
            io[0x02c / 2] = 0x0707, io[0x050 / 2] = 0x4000, io[0x052 / 2] = 0x4800, io[0x0bc / 2] = 1, io[0x0d0 / 2] = 0x401, io[0x0d4 / 2] = 1;
            io[0x0e0 / 2] = 8, io[0x0ec / 2] = 0x3f03, io[0x1a2 / 2] = 1, io[0x224 / 2] = 3, io[0x230 / 2] = 0x47;
        }
        return;
    }
    case 0x030:  // RXCNT
        q = nv & 0xff0e;
        if (nv & 1) io[0x054 / 2] = io[0x056 / 2] & 0xfff;
        if (nv & 0x80) io[0x098 / 2] = io[0x094 / 2], io[0x094 / 2] = 0, w.ready = 0;
        return;
    case 0x036:  // POWER_US
        q = nv & 3;
        wake_up(d);
        return;
    case 0x03c:  // POWERSTATE: on, in a moment
        q = (u16)((q & 0x300) | (nv & 3));
        if ((nv & 2) && !w.wake_at) w.wake_at = d.sys_cycles + cycles_of(100), wake_up(d);
        return;
    case 0x040:  // POWERFORCE
        q = nv & 0x8001;
        if (nv & 0x8000) {
            if (nv & 1) sleep(d), io[0x0b0 / 2] = 0, w.wake_at = 0;
            else io[0x03c / 2] &= (u16)~0x300;
        }
        return;
    case 0x070: {  // the memory written a half-word at a time
        const u32 at = io[0x068 / 2] & 0x1ffe;
        d.wifi_ram[at / 2] = nv;
        u32 next = (at + 2) & 0x1ffe;
        if (next == (u32)(io[0x074 / 2] & 0x1ffe)) next += io[0x076 / 2] * 2;
        io[0x068 / 2] = (u16)(next & 0x1ffe);
        if (io[0x06c / 2] && --io[0x06c / 2] == 0) irq(d, 8);
        return;
    }
    case 0x090: q = io[0x118 / 2] ? nv : (u16)(nv & 0x7fff); return;  // (a command only while its time lasts)
    case 0x0ac: io[0x0b0 / 2] &= (u16)~(v & 0xf); return;  // TXREQ: taken back, asked for
    case 0x0ae: io[0x0b0 / 2] |= v & 0xf; return;
    case 0x0b4: {  // what was to be sent, dropped
        static const u16 k[] = {0x0a0, 0x090, 0x0a4, 0x0a8, 0, 0, 0x098, 0x094};
        for (int i = 0; i < 8; i++)
            if (k[i] && ((v & mask) >> i & 1)) io[k[i] / 2] &= 0x7fff;
        return;
    }
    case 0x0ea:
        q = nv & 1;
        if (nv & 2) beacon_event(d, true);
        return;
    case 0x0f0: case 0x0f2: case 0x0f4: case 0x0f6: {
        const int at = (int)(r - 0x0f0) * 8;
        w.compare = (w.compare & ~(0xffffull << at)) | (u64)(v & (r == 0x0f0 ? 0xfc00 : 0xffff)) << at;
        if (r == 0x0f0) w.beacon_held = v & 1;
        return;
    }
    case 0x0f8: case 0x0fa: case 0x0fc: case 0x0fe: {
        const int at = (int)(r - 0x0f8) * 8;
        w.count = (w.count & ~(0xffffull << at)) | (u64)v << at;
        return;
    }
    case 0x11c: case 0x110: w.pre_done = false; q = nv; return;
    case 0x158: {  // the baseband's serial line: 5: write, 6: read
        q = nv;
        const u32 b = nv & 0xff;
        const int op = nv >> 12, fixed = bb_fixed(b);
        if (op == 5 && fixed < 0) d.wifi_bb[b] = (u8)io[0x15a / 2];
        if (op == 6) io[0x15c / 2] = fixed >= 0 ? (u8)fixed : d.wifi_bb[b];
        return;
    }
    case 0x094:  // (the next command's answer)
        q = nv;
        if (d.log_level > 1) log("[wifi] %llu answer ready: %04x\n", (unsigned long long)us_of(d.sys_cycles), nv);
        early_answer(d);
        return;
    case 0x028: case 0x02a: {  // (its number in the room: told at once, for the room's DS to wait for its answers)
        const int was = number(d);
        q = nv & kept(r);
        if (number(d) != was && d.wifi_next != ~0ull) {
            u8 self[6];
            mac_at(d, 0x018, self);
            link::set_self(self, number(d));
        }
        return;
    }
    default: q = nv & kept(r); return;
    }
}

std::string wifi_says(Ds &d) {
    if (d.wifi_next == ~0ull || (reg(d, 0x036) & 1)) return "The game's wireless is off now.";
    if (const int n = link::consoles()) return "In a room of this DS's, with " + std::to_string(n) + (n == 1 ? " other." : " others.");
    if (link::joined()) return "In another DS's room.";
    std::vector<link::Room> rooms;
    link::rooms(rooms);
    if (!rooms.empty()) return std::to_string(rooms.size()) + (rooms.size() == 1 ? " DS with a room was found." : " DSs with a room were found.");
    return reg(d, 0x080) & 0x8000 ? "A room is open: nobody has come yet." : "Looking for others.";
}

void wifi_log(Ds &) {
    if (!w.n_tx && !w.n_rx) return;
    log("[wifi] sent %u (%u commands, %u answers here before, %u missing), heard %u, dropped %u; %u sent again, %u changed, waited %.1f ms, %.1f at most\n", w.n_tx, w.n_cmd,
        link::were_ready(), w.n_lost, w.n_rx, w.n_dropped, link::asked_again(), w.n_changed, link::waited_ns() / 1e6, link::waited_most_ns() / 1e6);
    w.n_tx = w.n_rx = w.n_cmd = w.n_lost = w.n_dropped = w.n_changed = 0;
}
void wifi_quit() { link::stop(); }

}  // namespace ds
