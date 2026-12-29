// 3ds-nx DS: a Nintendo DS game's two processors and the hardware around them, for a game the user dumped from their own card.
//
// The game's code runs in the interpreter here (arm.cpp), and later, where the recompiler found it, as C (recomp.cpp). Everything
// the code touches that isn't memory is here too: the display engines (gpu2d.cpp, gpu3d.cpp), sound (spu.cpp), the card (cart.cpp),
// timers, DMA, the processors' FIFO, the touch screen and firmware behind SPI (spi.cpp), and the BIOS's calls, done in C (bios.cpp).
#pragma once
#include "rom.h"
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace ds {

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

struct Ds;
struct Dsi;  // a DSi's own half (dsi.h)

// processor modes, as the low five bits of the CPSR have them, and the bank each uses
enum { M_USR = 0x10, M_FIQ = 0x11, M_IRQ = 0x12, M_SVC = 0x13, M_ABT = 0x17, M_UND = 0x1b, M_SYS = 0x1f };

// What the translated code (jit.cpp) reads through the processor's pointer
struct JitCpu {
    u8 **ptw;        // as Cpu::pt, for writes: none either where translated code came from (without the translator: pt itself)
    void **slots;    // its blocks' exits to known addresses: where each goes on
    u32 *slot_key;   // and the address (bit 0: Thumb)
    void *jt;        // computed jumps: blocks by address
    void *fn[20];    // what it calls: the interpreter for an ARM instruction and a Thumb one, memory that isn't plain... (jit.cpp)
    u32 buf[16];     // registers on their way to or from such memory
    s64 held;        // time taken from the budget so that translated code stops at its block's end, given back there
    s64 total;       // cycles + budget while translated code runs
    s32 link;        // the exit it left through, to be joined to its block (-1: none)
    u32 idle;        // left at a jump back that may be a wait loop
    void *host;
    bool on;
    alignas(4) u8 flag[4];  // on a PC, V C Z N while translated code runs (jit_x64.h)
};

struct Cpu {
    u32 r[16];
    u32 cpsr, spsr;
    u32 bank13[6], bank14[6], bankspsr[6];  // usr/sys, fiq, irq, svc, abt, und
    u32 usr8[5], fiq8[5];                   // r8-r12 out of and in FIQ mode
    bool arm9;
    bool fast;        // (a DSi's ARM9 at its 134 MHz)
    u8 **pt;          // a host pointer for each 4 KB page the processor can read and write as plain memory; null: I/O (slow path)
    const u8 **ptx;   // the same, for fetching code (the ARM9's ITCM and the BIOS at once)
    Ds *ds;
    s64 budget;       // system cycles (33.5 MHz) left in this slice
    u64 cycles;       // all run so far, in system cycles
    bool halted;
    bool intrwait;    // in IntrWait: the flags it waits for were cleared already
    u32 ie, iflags, ime;
    u32 last_pc;      // (for the log)
    // CP15 (ARM9)
    u32 cp15_ctrl, dtcm_reg, itcm_reg, dtcm_base, dtcm_size, itcm_size;
    u64 steps;
    std::vector<u32> *trace_calls;  // (the recompiler's: where calls went, Thumb ones with bit 0; null: not noted)
    // a wait loop: a short jump back to where it was, with the same registers and nothing written since (cpu_run)
    u32 writes;
    u32 left_sp;  // the system mode's stack pointer when the processor last left that mode for another
    u32 idle_pc, idle_hash, idle_writes;
    bool idle;  // in such a loop: nothing run until an interrupt or the next line's events (ds.cpp)
    u64 timers_at;  // the time at which one of its timers next overflows and that matters (timers_catch_up): nothing to look at before
    JitCpu jc;
};

// what n instructions take, in system cycles: one each, the ARM7 two. A DSi's ARM9 has twice the clock and the same memory: three quarters of one
// (with half of one, a request of the SDK's file system came before the ARM7 was done with the one before, which it then lost)
inline s64 cost_of(const Cpu &c, u32 n) { return !c.arm9 ? 2 * n : c.fast ? (3 * n + 3) / 4 : n; }

// a DMA channel
struct Dma {
    u32 src, dst, cnt;     // as written
    u32 cur_src, cur_dst, left;
    bool active;
    u32 fill;              // ARM9: DMA fill (0x040000E0)
};

struct Timer {
    u16 reload, ctrl;
    u32 counter;   // 16.16: the count and the system cycles toward the next tick, scaled
    u64 last;      // when it was last brought up to date
};

struct Fifo {
    u32 q[16];
    int n = 0, head = 0;
    void clear() { n = head = 0; }
    bool push(u32 v) {
        if (n == 16) return false;
        q[(head + n++) & 15] = v;
        return true;
    }
    u32 pop() {
        if (!n) return 0;
        u32 v = q[head];
        head = (head + 1) & 15, n--;
        return v;
    }
    u32 peek() const { return n ? q[head] : 0; }
};

// A frame's 2D picture as the display saw it: each line's display registers as they were at its hblank, and the memory the engines
// read (palette, OAM, VRAM and the banks' maps, the 3D picture) as it was when the last line ended. It is drawn whole at the start
// of vblank (gpu2d_render), here or on another core (Ds::frame2d_ready), while the next frame runs. (The names are Ds's own.)
// A screen's picture can show more of the game than a DS does (an option): this many pixels past each side (x), and past the top and the
// bottom (y). Its lines are 256 + 2x pixels, one after another, and it has 192 + 2y of them.
constexpr int k_around_x = 44, k_around_y = 48;
constexpr int k_most_px = (256 + 2 * k_around_x) * (192 + 2 * k_around_y);
struct Around {
    int x = 0, y = 0;
    int w() const { return 256 + 2 * x; }
    int h() const { return 192 + 2 * y; }
};

// which bank each 16 KB of VRAM are of (A to I, one after the other)
constexpr u8 k_bank_of[41] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 4, 5, 6, 7, 7, 8};
// What DMA put in video memory or the palettes at each line's hblank, while the picture was being shown: some games keep no more than a
// row of a background there, and send the next one at each line. Each one's place, and what was there before (or, once put
// back for the lines above to be drawn, what it left there: gpu2d.cpp, Sending).
struct Sent2D {
    struct One {
        u8 line, engine;  // (engine: 0 A, 1 B)
        bool palette;
        u32 at, n, data;
    } one[2048];
    u8 data[256 * 1024];
    int count = 0;
    u32 used = 0;
};
struct Frame2D {
    Around around[2];     // (the top screen, the bottom one)
    bool remember[2] = {};  // (what is past the edges of a flat game's screens, the top one and the bottom one: what it showed there before, beyond2d.h)
    bool deep3d = false;  // (the 3D picture is a scene seen in perspective, drawn past the screen's edges too)
    bool beside3d = false;  // (it's flat, and drawn past them too: Frame3D::beside)
    u8 io[192][2][0x70];  // engine A's registers 0x000-0x06f, engine B's 0x1000-0x106f
    u16 powcnt[192];
    u8 palette[0x800], oam[0x800];
    u8 vram[656 * 1024];
    u32 vram_stamp[9] = {};  // (each bank's when it was last copied: Ds::bank_stamp)
    u32 map_lcdc[41];
    u32 map_bga[32], map_bgb[8], map_obja[16], map_objb[8];
    u32 map_bgext_a[4], map_bgext_b[4], map_objext_a, map_objext_b;
    u32 fb3d[256 * 192];
    bool has3d;
    bool gpu3d;    // the 3D drawn by a GPU only (fb3d not drawn): each pixel the 3D may cover is told both ways (gpu2d.cpp: mix_code)
    u32 serial3d;  // the 3D picture's (gpu3d_snapshot): its polygons, for a GPU to draw them again larger
    bool native3d; // the 3D only at the DS's own size (a game that captures it shows it from memory too: both must look the same)
    bool main_shown;            // main_line holds what main memory gave the display
    u16 main_line[192][256];    // (DISPCNT's mode 3, or a capture from it)
    Sent2D sent;
    u32 cap = 0;        // DISPCAPCNT, if this frame's picture is to be taken into VRAM (gpu2d_capture); 0: no
    bool cap_3d;        // (with fb3d as its 3D)
    u8 see3d[192]; // with the GPU's 3D only: the lines where it may be see-through (blended with what's under it)
    u8 span3d[192][2];  // and where on each line it may be at all: x from [0] to [1] (none if [0] > [1])
};

// A 3D picture's polygons as the rendering engine drew them (gpu3d.cpp), for a GPU to draw them again at a higher resolution, and
// the texture memory they read. Kept for a few pictures (gpu3d_snapshot).
constexpr int k_polys = 3072;  // (the DS's 2048, and those past the screen's edges)
struct Poly3D {
    u8 nv;
    bool translucent, flat;  // (flat: placed on the screen without perspective)
    u32 attr, tex, pltt;
    float v[10][9];  // each corner: x, y on the 256x192 screen, z (or w), w; r, g, b (0-31); s, t (texels)
};
struct Frame3D {
    u32 serial;
    u16 disp3d;
    bool wbuf;
    u16 clear_color, clear_alpha, clear_depth;
    u8 alpha_ref;
    u16 toon[32];
    int npolys;
    bool textured;            // tex and pal hold the texture memory
    Around around;            // how far past the screen its scene goes
    bool deep;                // something in it is seen in perspective: a scene, not a flat picture
    bool beside;              // a flat one with a place of squares, and what is known of it past the screen's edges (beyond3d.h)
    Poly3D polys[k_polys];
    u8 tex[512 * 1024];       // the four texture slots, one after the other
    u8 pal[128 * 1024];       // the eight palette slots
    // what each slot was copied from, and that bank's stamp then (Ds::bank_stamp): the same, and there is nothing to copy
    u32 tex_from[4], tex_stamp[4], pal_from[8], pal_stamp[8];
    u64 textures;             // a number for all that tex and pal hold: two pictures with the same have the same
};

struct Ds {
    // memory
    u8 *main_ram;      // 4 MB (a DSi's: 16)
    u8 *swram;         // 32 KB shared
    u8 *wram7;         // 64 KB, the ARM7's own
    u8 *itcm, *dtcm;   // 32 KB, 16 KB
    u8 *palette;       // 2 KB: engine A's 1 KB, engine B's
    u8 *oam;           // 2 KB
    u8 *vram;          // 656 KB: banks A to I, one after the other
    u8 *bios9, *bios7; // our own small BIOS code (bios.cpp): the exception vectors
    u8 *zero_page;     // reads of unmapped memory
    u8 *junk_page;     // writes to it
    u32 ram_mask = 0x3fffff;
    std::shared_ptr<Dsi> dsi;  // the game is a DSi's own (load_rom); null: a DS's
    u64 dsi_next = ~0ull;      // when the DSi's own hardware needs its next turn (as wifi_next)
    Cpu c9, c7;
    Rom rom;
    std::string save_path;

    // I/O
    // what the firmware says of this DS, set before reset: its MAC address (wifi.cpp), its owner's name (UTF-16) and language
    u8 mac[6] = {0x00, 0x09, 0xbf, 0x12, 0x34, 0x56};
    u16 nick[10] = {'P', 'l', 'a', 'y', 'e', 'r'};
    int language = 1;
    u16 keyinput = 0x3ff, extkeyin = 0x7f;
    bool touching = false;
    u16 touch_x = 0, touch_y = 0;
    u16 vcount = 0;
    u32 swaps3d = 0;  // (the 3D pictures the game finished: its own frame rate, for the overlay)
    u16 dispstat[2] = {0, 0};
    u8 vramcnt[10] = {};
    u8 wramcnt = 3;
    u16 powcnt1 = 0, powcnt2 = 0;
    u16 exmemcnt = 0;
    u8 postflg9 = 1, postflg7 = 1;
    Dma dma9[4], dma7[4];
    Timer tm9[4], tm7[4];
    u16 ipcsync9 = 0, ipcsync7 = 0;
    u16 fifocnt9 = 0x0101, fifocnt7 = 0x0101;
    Fifo f9to7, f7to9;
    u32 fifo_last9 = 0, fifo_last7 = 0;
    // math
    u16 divcnt = 0, sqrtcnt = 0;
    s64 div_numer = 0, div_denom = 0, div_result = 0, div_rem = 0;
    u64 sqrt_param = 0;
    u32 sqrt_result = 0;
    bool div_due = false, sqrt_due = false;  // (worked out when the result is read: a game writes the numbers in two to four pieces)
    // card
    u16 auxspicnt = 0;
    u8 auxspidata = 0;
    u32 romctrl = 0;
    u8 romcmd[8] = {};
    u32 rom_addr = 0, rom_left = 0, rom_data_pos = 0;
    u8 rom_buf[0x4000];
    u32 rom_buf_len = 0;
    std::vector<u8> save;
    int save_kind = 0;       // 0 none yet, 1 EEPROM 512 B, 2 EEPROM, 3 flash
    u8 save_cmd = 0;
    u32 save_addr = 0;
    int save_step = 0;
    bool save_wen = false, save_dirty = false, save_kept = true;
    int save_sums = 0;  // the checksums still to be looked for in a save that was there at the start (bios.cpp: an older version's)
    bool save_opened = false, save_sure = false;  // the file looked for; the kind settled by the game's own commands
    bool save_ir = false, save_ir_on = false;     // a card with an infrared port in front of its memory
    u8 save_ir_cmd = 0;
    std::vector<u8> save_bytes;                   // the command's bytes so far
    // SPI (ARM7)
    u16 spicnt = 0;
    u8 spidata = 0;
    int spi_dev_step = 0;
    u8 tsc_cmd = 0;
    u16 tsc_val = 0;
    u8 pm_reg = 0, pm_regs[8] = {};
    bool pm_read = false;
    u8 fw_cmd = 0;
    u32 fw_addr = 0;
    int fw_step = 0;
    bool fw_wen = false;
    std::vector<u8> firmware;
    // RTC
    u16 rtc = 0;
    int rtc_bit = 0, rtc_byte = 0;
    u8 rtc_cmd = 0, rtc_status1 = 0, rtc_status2 = 0, rtc_out[8] = {};
    int rtc_out_n = 0;
    u32 rtc_shift = 0;
    // display
    u8 io9[0x2000];          // the ARM9's display registers as written (engine A at 0x000, engine B at 0x1000), and others kept plainly
    u8 io7[0x600];           // the ARM7's sound registers and others kept plainly
    u32 frame = 0;
    u32 fb[2][256 * 192];    // the two screens, 0 top 1 bottom, as 0xAABBGGRR
    bool remember[2] = {};   // (Frame2D's)
    Around around[2];        // more of them wanted (with a thread that draws the frame: gpu2d_render's caller)
    bool fb_ready = false;
    bool closed = false;  // a DSi's game that went back to the console's menu: whoever runs it shows its own
    // the recompiled ARM9's clock (recomp.cpp): the system's cycles into the line, and what is done at a frame's end
    int sys_pos = 0;
    void (*frame_end)(Ds &) = nullptr;
    void (*audio_out)(const s16 *lr, int n) = nullptr;  // the sound, stereo at 32728 Hz, as it's made
    // the 2D picture: the lines' registers as the display passes them, then the whole frame's (Frame2D)
    u8 line_io[192][2][0x70];
    u16 line_pow[192];
    Frame2D *f2d = nullptr;
    Sent2D *sent = nullptr;  // this frame's, so far
    // Set: the frame is handed to another thread to draw. frame2d_wait returns once the last one is drawn (f2d is free to fill
    // again), frame2d_ready hands it over. Unset: drawn into fb at once.
    void (*frame2d_wait)(void *) = nullptr;
    void (*frame2d_ready)(void *) = nullptr;
    void *frame2d_user = nullptr;
    // A capture being made by the thread that draws the frame: the bank it goes into (-1: none). The processors' pages of that bank
    // are taken away meanwhile, so whatever touches it comes the slow way and waits (vram_wait).
    u16 wifi_io[0x800] = {}, wifi_ram[0x1000] = {};  // the wireless chip's registers and memory (wifi.cpp)
    u8 wifi_bb[0x100] = {};
    u64 sys_cycles = 0, wifi_next = ~0ull;  // the system's time, and when that chip needs its next turn
    // the ARM9 on a long run, the ARM7 asleep (run_cycles): cut, it stops at once, with cut_left of its time not used
    bool long9 = false, cut = false;
    s64 cut_left = 0;

    int cap_bank = -1;
    int cap_done = 1;  // (written by that thread)
    // Set: the 3D picture is drawn on another thread while the next frame runs; job3d_wait returns once it's drawn. Unset: at once.
    // Unset: a GPU draws the 3D (larger), and the CPU doesn't draw it at all; the 2D tells, where the 3D may be, how each pixel is
    // with it and without it (Frame2D::gpu3d)
    bool cpu3d = true;
    int capturing = 0;       // frames left in which the CPU draws the 3D too, because a late one was captured (gpu2d.cpp)
    bool main_shown = false;
    u16 main_line[192][256];
    void (*job3d_start)(void *user, void (*fn)(void *), void *arg) = nullptr;
    void (*job3d_wait)(void *user) = nullptr;
    void *job3d_user = nullptr;

    // vram mapping: for each 16 KB of each region, the bank offset (or ~0 for none)
    u32 map_lcdc[41];
    u32 map_bga[32], map_bgb[8], map_obja[16], map_objb[8];
    u32 map_bgext_a[4], map_bgext_b[4], map_objext_a, map_objext_b;
    u32 map_tex[4], map_texpal[8];
    // changed when a bank is given another use or captured into. While it is the 3D's (textures, palettes) the processors can't write in it
    u32 bank_stamp[9] = {};
    u32 banks_open = ~0u;  // (a bit each) the ones a processor can write in now (map_vram)
    u32 map_arm7[2];

    // log
    int log_level = 1;
    u32 unknown_io_told = 0;
};

// ds.cpp
bool load_rom(Ds &d, const std::string &path, std::string *err);
// secure.cpp: a file with the start of its program encrypted, as its card has it, opened in memory with what the player's console gave
extern std::string keys_folder;
bool open_secure_area(Rom &rom, std::string *err);
void reset(Ds &d);
void run_frame(Ds &d);
void sys_start(Ds &d);                 // the recompiled ARM9's clock: the first line's events
void sys_advance(Ds &d, s64 cycles);
void recomp_init(Ds &d);               // recomp.cpp (DS_RECOMP): the ARM9 as recompiled C
void recomp_quit();          // (at the end: the guest threads, ended)
void recomp_frame(Ds &d);   // the system without the ARM9: the ARM7, the lines' events, the timers
void recomp7_init(Ds &d);   // recomp7.cpp (DS_RECOMP7): the ARM7 as recompiled C, on fibers of its own
void arm7_run(Ds &d);       // (its budget's cycles, then back)
int recomp7_switches();     // its threads' switches since the last call
u64 recomp7_interp_steps();  // instructions it left to the interpreter since the last call
void raise_irq(Cpu &c, int bit);
void log(const char *fmt, ...);

// mem.cpp
void map_memory(Ds &d);   // the page tables, after a VRAM, WRAM or TCM change
u8 rd8_io(Cpu &c, u32 a);
u16 rd16_io(Cpu &c, u32 a);
u32 rd32_io(Cpu &c, u32 a);
void wr8_io(Cpu &c, u32 a, u8 v);
void wr16_io(Cpu &c, u32 a, u16 v);
void wr32_io(Cpu &c, u32 a, u32 v);
u8 *vram_at(Ds &d, const u32 *map, int pages, u32 off);  // a display engine's view of VRAM: null where nothing is mapped

inline u8 rd8(Cpu &c, u32 a) {
    u8 *p = c.pt[a >> 12];
    return p ? p[a & 0xfff] : rd8_io(c, a);
}
inline u16 rd16(Cpu &c, u32 a) {
    a &= ~1u;
    u8 *p = c.pt[a >> 12];
    if (p) {
        u16 v;
        memcpy(&v, p + (a & 0xfff), 2);
        return v;
    }
    return rd16_io(c, a);
}
inline u32 rd32(Cpu &c, u32 a) {
    a &= ~3u;
    u8 *p = c.pt[a >> 12];
    if (p) {
        u32 v;
        memcpy(&v, p + (a & 0xfff), 4);
        return v;
    }
    return rd32_io(c, a);
}
#ifdef DS_JITCHECK
extern bool jit_logging;
void jit_log_write(Cpu &c, u32 a, u32 size);
#define JIT_LOG(n) if (jit_logging) jit_log_write(c, a, n)
#else
#define JIT_LOG(n)
#endif
inline void wr8(Cpu &c, u32 a, u8 v) {
    c.writes++;
    JIT_LOG(1);
    u8 *p = c.jc.ptw[a >> 12];
    if (p) p[a & 0xfff] = v;
    else wr8_io(c, a, v);
}
inline void wr16(Cpu &c, u32 a, u16 v) {
    c.writes++;
    a &= ~1u;
    JIT_LOG(2);
    u8 *p = c.jc.ptw[a >> 12];
    if (p) memcpy(p + (a & 0xfff), &v, 2);
    else wr16_io(c, a, v);
}
inline void wr32(Cpu &c, u32 a, u32 v) {
    c.writes++;
    a &= ~3u;
    JIT_LOG(4);
    u8 *p = c.jc.ptw[a >> 12];
    if (p) memcpy(p + (a & 0xfff), &v, 4);
    else wr32_io(c, a, v);
}

// arm.cpp
void cpu_reset(Cpu &c, bool arm9, Ds *d);
void cpu_run(Cpu &c);               // until the budget is spent, or it halts
void cpu_step(Cpu &c);              // one instruction (the recompiled ARM9's interpreter)
void cpu_exec_arm(Cpu &c, u32 w);   // an ARM instruction at r[15]
void cpu_exec_thumb(Cpu &c, u32 h);
// jit.cpp (DS_JIT): the processors' code translated to the console's own as it runs
extern bool jit_wanted;                   // (set before reset: false leaves it all to the interpreter)
void jit_init(Ds &d);
void jit_run(Cpu &c);                     // cpu_run, through translated blocks
void jit_write(Cpu &c, u32 a, u32 size);  // before a write to a page translated code came from
void jit_mapped(Ds &d, bool vram_only);   // after the page tables were made again
void jit_stats(Ds &d);
void jit_quit(Ds &d);                     // at the program's end: its code memory given back (the next program crashes otherwise)
u32 cpu_cp(Cpu &c, u32 w, u32 value);
void cpu_msr(Cpu &c, u32 v, u32 fields);
void cpu_return(Cpu &c, u32 to);          // from an exception: the CPSR from the SPSR
void set_mode(Cpu &c, u32 mode);
void take_irq(Cpu &c);
inline bool irq_pending(const Cpu &c) { return (c.ie & c.iflags) != 0; }

// bios.cpp
void bios_init(Ds &d);
bool bios_swi(Cpu &c, u32 n);       // false: the instruction runs again (waiting)

// dma / timers (ds.cpp)
void dma_write_cnt(Cpu &c, int ch);
void dma_trigger(Cpu &c, int mode);  // ARM9 modes: 1 vblank 2 hblank 3 display start 4 main display 5 card 6 GBA slot 7 GX fifo
void timer_write(Cpu &c, int i, u16 ctrl);
u16 timer_read(Cpu &c, int i);
void timers_catch_up(Cpu &c);

// cart.cpp
void cart_write_romctrl(Ds &d, Cpu &c, u32 v);
u32 cart_read_data(Ds &d, Cpu &c);
void cart_spi_write(Ds &d, u8 v);
void save_flush(Ds &d);

// spi.cpp
void spi_write(Ds &d, u8 v);
void rtc_write(Ds &d, u16 v);
void firmware_build(Ds &d);

// gpu2d.cpp
void gpu2d_line(Ds &d, int line);     // a line's registers, at its hblank
void gpu2d_sent(Ds &d, u32 to, u32 n);  // n bytes are about to be written there (the ARM9's address) by a DMA at this line's hblank
void gpu2d_main_line(Ds &d, int line, const u16 *px);  // a line of the picture main memory gives the display (DMA mode 4)
bool gpu3d_stalled();     // the ARM9 writes to a full FIFO: held up until the vblank
bool gpu3d_fifo_takes();  // less than half full: a DMA to it may go
u16 wifi_read(Ds &d, u32 a);           // wifi.cpp: the ARM7's wireless chip
void wifi_write(Ds &d, u32 a, u16 v, u16 mask);
void wifi_reset(Ds &d);
void wifi_run(Ds &d);
void wifi_log(Ds &d);                  // its frames since the last call
void wifi_quit();                      // the link to the other consoles, closed
std::string wifi_says(Ds &d);           // what it is doing, in words for the menu
void gpu2d_capture(Ds &d);            // the thread that draws the frame: its capture first (nothing if there is none)
void vram_stamp(Ds &d, int bank);    // mem.cpp: a bank's contents may be others from now on (-1: every bank's)
void vram_lend(Ds &d, int bank);      // mem.cpp: the processors' pages of a bank taken away, until vram_wait
bool vram_wait(Ds &d);                // the bank's capture waited for and its pages given back; false: none was away
void gpu2d_frame(Ds &d);              // the frame's memory, at the start of vblank, then drawn or handed over
// a frame's two screens; aux (or null): how the 3D takes part in each pixel, for a GPU that draws it larger (gpu2d.cpp: mix_code)
// (each as large as Frame2D::around says)
void gpu2d_render(const Frame2D &f, u32 *const out[2], u32 *const aux[2] = nullptr);
// The same by more than one thread: begin on one of them, work on each (it returns when no lines are left to take; those of engine A
// first, or B's), and once all are back, end
struct Share2D {
    void begin(const Frame2D &f, u32 *const out[2], u32 *const aux[2]);
    void work(bool a_first);
    void end();

private:
    const Frame2D *f = nullptr;
    u32 *out[2] = {}, *aux[2] = {};
    bool has_aux = false, sends[2] = {};
    u64 on[2][192 + 2 * k_around_y][2];  // each engine's sprites on each line
    std::atomic<int> next[2], ready[2];  // each engine's next line, and its memory of what is past the screen: 0 to be done, 1 being, 2 done
};
// gpu3d.cpp
void gpu3d_reset(Ds &d);
void gpu3d_write(Ds &d, u32 a, u32 v, int size);
u32 gpu3d_read(Ds &d, u32 a, int size);
void gpu3d_vblank(Ds &d);
void gpu3d_late(Ds &d);
void gpu3d_render(Ds &d);
void gpu3d_help();                          // from a core with time to spare: bands of the 3D picture being drawn, if there are any left
void gpu3d_fifo_irq(Ds &d);                 // the geometry FIFO's interrupt, if the game asks for it
void gpu3d_fifo_push(u32 v);                // a word into the geometry FIFO (what a write to 0x4000400 does)
void gpu3d_fifo_run(const u32 *p, u32 n);   // that many, one after another in memory
const u32 *gpu3d_line(Ds &d, int line);   // the 3D picture's line, 0xAABBGGRR with the alpha as 0-31 in the top byte; null: none
void gpu3d_run_fifo(Ds &d);
bool gpu3d_deep();                          // the last picture is a scene in perspective, drawn past the screen's edges
bool gpu3d_beside();                        // or a flat one with more past them (Frame3D::beside)
u32 gpu3d_serial();                         // the last picture's serial (0: none)
// the last picture: the lines (192) where it may be see-through (1, else 0), and where on each it may be at all (x from, to;
// none: from > to)
void gpu3d_see_through(u8 *lines, u8 (*span)[2]);
const u32 *gpu3d_pixels(Ds &d);  // the whole picture from the CPU, drawn now if only the GPU was to (null: none yet)
const Frame3D *gpu3d_snapshot(u32 serial);  // its polygons, while they're kept (the last 4 pictures); else null
u32 gpu3d_texel(const Frame3D &f, u32 tex, u32 pltt, int s, int t);  // BGR555, alpha 0-31 from bit 16
// The geometry engine on a thread of its own: spawn starts one running run(arg) (it returns after gpu3d_geometry_stop; join it
// then). Its commands are queued for it; what needs its state (a read of its registers, the swap at vblank) waits for the queue.
void gpu3d_geometry_thread(void (*spawn)(void (*run)(void *), void *arg, void *user), void *user);
void gpu3d_geometry_stop();
u64 gpu3d_geometry_waited_ns();             // how long the game waited for it, since the last call
// spu.cpp
void spu_reset();
void spu_write(Ds &d, u32 a, u32 v, int size);
void spu_run(Ds &d, u32 cycles);  // the machine's time: samples made, handed to Ds::audio_out
void spu_flush(Ds &d);

}  // namespace ds
