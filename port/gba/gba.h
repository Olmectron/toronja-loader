// The Game Boy Advance: an ARM7TDMI at 16.78 MHz and the hardware around it, for a game the user dumped from their own cartridge.
//
// Time is counted in the processor's cycles, waits included. The processor runs to the next event (a line's start or its blank, a timer
// that raises something); what reads or changes the hardware in between is told the cycle it does so at.
#pragma once
#include "blip.h"
#include "psg.h"

#include <stdlib.h>

namespace gbx {

struct Gba;
struct GbaRec;
struct Cable;

enum { M_USR = 0x10, M_FIQ = 0x11, M_IRQ = 0x12, M_SVC = 0x13, M_ABT = 0x17, M_UND = 0x1b, M_SYS = 0x1f };
enum { T_BIT = 0x20, I_BIT = 0x80 };
enum { IRQ_VBLANK = 1, IRQ_HBLANK = 2, IRQ_VCOUNT = 4, IRQ_TIMER0 = 8, IRQ_SERIAL = 0x80, IRQ_DMA0 = 0x100, IRQ_KEYPAD = 0x1000 };

// What an instruction costs besides its memory accesses (gba_cost): kinds alike share one
enum { C_PLAIN, C_SHIFTREG, C_MUL, C_LOAD, C_STORE, C_SWAP, C_COUNT };

struct ArmCpu {
    u32 r[16];     // r[15]: the next instruction's address
    u32 cpsr, spsr;
    u32 bank13[6], bank14[6], bankspsr[6];  // usr/sys, fiq, irq, svc, abt, und
    u32 usr8[5], fiq8[5];
    s64 budget;    // cycles left to the next event
    s64 deadline;  // that event's time
    u32 ahead;     // translated code: cycles of its block taken before their time
    u32 leave;     // something to look at before the next instruction: an interrupt, a wait, another event
    u32 halted;
    u32 intrwait;  // in IntrWait: its flags were already cleared
    // the translated code's own (rec_gba.cpp): of this run of the program, not of the machine
    u32 link, raw;
    u32 buf[16];
    u64 host[20];
};

// A page of 1 KB (rdp, wrp): where its memory is, and in the address's low bits what an access costs (bits 0-3: 8 or 16 bits, 4-8: 32 bits;
// bit 9, for writes: not a byte at a time). 0: not plain memory, or memory whose writes must be seen.
constexpr u32 k_page = 10, k_pages = 1u << 22;
constexpr u64 k_tag = 1023, k_no_byte = 512;

struct GbaTimer {
    u16 reload, ctrl;
    u32 count;    // at `at`
    u64 at;
};
struct GbaDma {
    u32 src, dst, count;  // running
    bool on;
};

// Everything a saved state holds
struct GbaState {
    ArmCpu c;
    alignas(1024) u8 ewram[0x40000];
    alignas(1024) u8 iwram[0x8000];
    alignas(1024) u8 vram[0x18000];
    alignas(1024) u8 pal[0x400];
    alignas(1024) u8 oam[0x400];
    u8 io[0x400];
    u16 ie, iflag, ime;
    u32 bios_latch;
    u64 line_at;       // the present line's first cycle
    u32 line;
    bool in_hblank;
    u64 frames;
    s32 aff_x[2], aff_y[2];  // the affine backgrounds' point at this line
    GbaTimer timer[4];
    GbaDma dma[4];
    u32 dma_latch;
    // sound
    Psg psg;
    s8 fifo[2][32];
    u32 fifo_n[2], fifo_head[2];
    s32 fifo_out[2][2];
    s32 fifo_level[2];
    u16 keys;          // pressed (K_*)
    u64 serial_at;     // a transfer's end (0: none)
    // the cartridge
    u8 save[0x20000];
    u32 save_kind;     // SAVE_*
    u32 flash_state, flash_bank;
    bool flash_id, flash_erase;
    u32 ee_bits, ee_state, ee_addr, ee_count, ee_addr_bits;
    u64 ee_buf;
    u16 gpio_data, gpio_dir, gpio_ctrl;
    u32 rtc_state, rtc_bits, rtc_cmd, rtc_pos;
    u8 rtc_data[8], rtc_control;
    // the link (cable.cpp): a transfer's kind and what it brings; the wait for a program, with no cartridge; the cartridge's clock when linked
    // (these came later: a state from before has zeros)
    u32 link_kind, link_word;
    u16 link_in[4];
    u32 boot, boot_left, boot_size, boot_key, boot_crc, boot_sum;
    s64 clock_base;
    u64 clock_from;
    struct {
        u32 ret, left;  // where to go back to (bit 0: Thumb), the cycles to go
    } bios_wait[4];     // the BIOS's long functions going on, one within another's interrupt
    u32 bios_waits;
};
// The exact way's own (gba_exact.h)
struct GbaExact {
    u64 irq_at;             // the interrupt line's last rise, as the processor sees it
    u64 dma_at[4];          // when each channel begins (~0: not asked)
    u64 event;              // the time of the event being done (0: none)
    u64 pf_at;              // reading ahead: when the last halfword came; the next one's address for the processor; how many wait
    u32 pf_head, pf_count;
    u32 pipe[2];            // fetched: the next instruction, and the one after
    bool pf_on, prefetch;
    bool flush;             // they are to be fetched again
    bool seq, data_seq;     // the next fetch, the next access of data, follows the last one
    bool loaded;            // this instruction read something
    bool busy;              // since the loop's start (x_run): something was written, or read that time alone changes
    bool line, frame;       // the interrupt line; a frame ended in the middle of an instruction
    u8 n16[16], s16[16], n32[16], s32[16];
};
enum { SAVE_NONE, SAVE_SRAM, SAVE_FLASH64, SAVE_FLASH128, SAVE_EEPROM };

struct Gba {
    GbaState s;  // (first: the translated code finds the processor at the start)
    u64 *rdp = nullptr, *wrp = nullptr;  // by the address's page: to read, to write
    const u8 *rom = nullptr;
    u32 rom_size = 0;
    bool has_rtc = false;
    u8 bios[0x4000];
    u8 cost[16][2][C_COUNT];  // by the code's region (address bits 24-27) and state (Thumb 1)
    u8 refill[16][2];         // what a jump adds
    u8 data16[16], data32[16];
    u16 rom_waits = 0;        // the WAITCNT the costs of code in the cartridge were made with (one for the whole session)
    u32 pic[2][160][240];     // r | g << 8 | b << 16 | 0xff << 24; the one being drawn, and the last whole one
    int drawing = 0;
    bool skip_picture = false;  // (fast forward)
    struct Wide *wide = nullptr;  // (wide.h: more than the screen shows)
    bool save_dirty = false;
    u32 save_quiet = 0;         // frames since its last write
    s64 (*wall_clock)() = nullptr;  // seconds, local time (the cartridge's clock)
    Blip blip;
    GbaRec *rec = nullptr;
    Cable *cable = nullptr;     // the others it is linked to (cable.h), and its place among them
    u32 cable_id = 0;
    u32 port_use = 0;           // what the game did with its port since somebody looked (cable.h, PORT_*)
    u64 stop = ~0ull;           // where to stop, between two events (gba_run_to)
    bool stopped = false;
    bool exact = false;         // as the console itself, a cycle of the bus at a time; interpreted (gba_exact)
    GbaExact x = {};
    u32 ahead_pc = ~0u, ahead_op[2];  // code in video memory: the next instruction's address, and the two already fetched (arm_step)
    u64 ahead_at = 0;                 // when; any other time, they are read again
    void (*after)(Gba &) = nullptr;  // (the PC runner's comparison: after each run of translated code)
    u64 n_interp = 0;
    u32 colours[32768];
    bool plain = true;     // (they are the plain ones: ppu_colours)
    std::string trace;          // (the PC runner's)
    Gba() = default;
    Gba(const Gba &) = delete;
    ~Gba() { free(rdp), free(wrp); }
};

// ---- gba.cpp
void gba_init(Gba &g, const u8 *rom, u32 size, u16 rom_waits);
void gba_reset(Gba &g);
void gba_frame(Gba &g);                 // to the next vertical blank
bool gba_turn(Gba &g, bool one);        // a part of it: to the next event, or an instruction; true: the frame ended
void gba_keys(Gba &g, u32 k);
u16 gba_probe_waits(const u8 *rom, u32 size);
void gba_resched(Gba &g);               // the next event's time again, after a change
void gba_mapped(Gba &g);                // after a state is loaded: the page tables and what follows from it
const u32 *gba_picture(const Gba &g);
bool gba_events(Gba &g);                // true: a frame ended
static inline u64 gba_now(const Gba &g) { return (u64)(g.s.c.deadline - g.s.c.budget - (s64)g.s.c.ahead); }
void gba_irq(Gba &g, u32 flag);
void gba_check_irq(Gba &g);
static inline bool gba_irq_due(const Gba &g) { return g.s.ime && (g.s.ie & g.s.iflag) && !(g.s.c.cpsr & I_BIT); }

// ---- gba_exact.cpp
void gba_exact(Gba &g, bool on);        // at any time between frames
void x_costs(Gba &g);
u64 x_dma_cost(Gba &g, u32 src, u32 dst, u32 count, bool word);

// ---- gba_arm.cpp
void arm_set_mode(ArmCpu &c, u32 mode);
void arm_write_cpsr(Gba &g, u32 v);
void arm_msr(Gba &g, u32 v, u32 fields);  // fields: bits 16-19 of the instruction, and 16 for the SPSR
void arm_return(Gba &g, u32 to);          // the CPSR from the SPSR, and on at `to`
void arm_take_irq(Gba &g);
void arm_step(Gba &g);
void x_run(Gba &g);                       // the exact way: to the next event, or something to look at
void arm_exec(Gba &g, u32 word, bool thumb);  // (r[15] at the instruction; no cost taken)
extern u8 thumb_class[65536 >> 6], arm_class[4096];
void arm_tables();
static inline u32 thumb_cost_class(u16 h) { return thumb_class[h >> 6]; }
static inline u32 arm_cost_class(u32 w) { return arm_class[(w >> 16 & 0xff0) | (w >> 4 & 15)]; }

// ---- gba_mem.cpp
void gba_map(Gba &g);                     // the whole page table
void gba_costs(Gba &g);                   // after WAITCNT
u32 gba_rd8_slow(Gba &g, u32 a);
u32 gba_rd16_slow(Gba &g, u32 a);
u32 gba_rd32_slow(Gba &g, u32 a);
void gba_wr8_slow(Gba &g, u32 a, u32 v);
void gba_wr16_slow(Gba &g, u32 a, u32 v);
void gba_wr32_slow(Gba &g, u32 a, u32 v);
const u8 *gba_code(Gba &g, u32 a);        // where an instruction is, or null
void gba_dma_start(Gba &g, u32 when);     // the channels that wait for this (1 vblank, 2 hblank)
void gba_dma_fifo(Gba &g, int f);
void gba_dma_video(Gba &g);
void gba_dma_now(Gba &g, int n);
u32 gba_timer_count(Gba &g, int t, u64 now);

// (the address used is the aligned one; a rotated or sign-extended result is the instruction's business)
static inline u32 gba_rd32(Gba &g, u32 a) {
    const u64 e = g.rdp[a >> k_page];
    if (__builtin_expect(e != 0, 1)) return g.s.c.budget -= (e >> 4) & 31, ld<u32>((const u8 *)(e & ~k_tag) + (a & 0x3fc));
    return gba_rd32_slow(g, a & ~3u);
}
static inline u32 gba_rd16(Gba &g, u32 a) {
    const u64 e = g.rdp[a >> k_page];
    if (__builtin_expect(e != 0, 1)) return g.s.c.budget -= e & 15, ld<u16>((const u8 *)(e & ~k_tag) + (a & 0x3fe));
    return gba_rd16_slow(g, a & ~1u);
}
static inline u32 gba_rd8(Gba &g, u32 a) {
    const u64 e = g.rdp[a >> k_page];
    if (__builtin_expect(e != 0, 1)) return g.s.c.budget -= e & 15, *((const u8 *)(e & ~k_tag) + (a & 0x3ff));
    return gba_rd8_slow(g, a);
}
static inline void gba_wr32(Gba &g, u32 a, u32 v) {
    const u64 e = g.wrp[a >> k_page];
    if (__builtin_expect(e != 0, 1)) g.s.c.budget -= (e >> 4) & 31, st<u32>((u8 *)(e & ~k_tag) + (a & 0x3fc), v);
    else gba_wr32_slow(g, a & ~3u, v);
}
static inline void gba_wr16(Gba &g, u32 a, u32 v) {
    const u64 e = g.wrp[a >> k_page];
    if (__builtin_expect(e != 0, 1)) g.s.c.budget -= e & 15, st<u16>((u8 *)(e & ~k_tag) + (a & 0x3fe), (u16)v);
    else gba_wr16_slow(g, a & ~1u, v);
}
static inline void gba_wr8(Gba &g, u32 a, u32 v) {
    const u64 e = g.wrp[a >> k_page];
    if (__builtin_expect(e != 0 && !(e & k_no_byte), 1)) g.s.c.budget -= e & 15, *((u8 *)(e & ~k_tag) + (a & 0x3ff)) = (u8)v;
    else gba_wr8_slow(g, a, v);
}

// ---- gba_bios.cpp
void bios_init(Gba &g);
template <bool X> bool bios_swi(Gba &g, u32 n);             // false: the call isn't over (r[15] back at it)

// ---- gba_ppu.cpp
void ppu_line(Gba &g, u32 y);
void ppu_affine_write(Gba &g, u32 reg);   // a reference point was written
void ppu_colours(Gba &g, int how);        // 0 as they are, 1 as the console's own screen showed them

// ---- gba_sound.cpp
void sound_reset(Gba &g);
void sound_write(Gba &g, u32 reg, u16 v);  // 0x60 to 0xa7, a halfword
u16 sound_read(Gba &g, u32 reg);
void sound_fifo_push(Gba &g, int f, u32 word);
void sound_timer(Gba &g, int timer, u64 at);
int gba_audio(Gba &g, s16 *out, int most);  // the samples so far (48 kHz, stereo); how many

// ---- gba_cart.cpp
void cart_detect(Gba &g);
u32 cart_save_read(Gba &g, u32 a);
void cart_save_write(Gba &g, u32 a, u8 v);
u32 cart_eeprom_read(Gba &g);
void cart_eeprom_write(Gba &g, u32 bit, u32 dma_left);
bool cart_gpio_read(Gba &g, u32 a, u16 *v);
void cart_gpio_write(Gba &g, u32 a, u16 v);
std::vector<u8> gba_save_get(Gba &g);
void gba_save_set(Gba &g, const std::vector<u8> &v);


// ---- rec_gba.cpp: the translation. All of it does nothing in a build with no translator
void rec_gba_open(Gba &g, const std::string &learned);  // the whole image translated; `learned`: the file of jumps seen in past sessions
void rec_gba_close(Gba &g);
void rec_gba_wrote(Gba &g, u32 a, u32 size);            // a write to a page translated code came from
void rec_gba_forget(Gba &g);                            // memory was replaced
void rec_gba_here(Gba &g);                              // from now on this thread runs it, and not the one that did (rec.h, code_here)
bool rec_gba_run(Gba &g);                               // to the next event; false: no translator
void rec_gba_stats(Gba &g);
void rec_gba_dump(Gba &g, u32 key, const char *path);  // (a block's code, to look at)

}  // namespace gbx
