// The Game Boy and Game Boy Color: an SM83 at 4.19 MHz (or twice that) and the hardware around it.
//
// Time is counted at 8.388608 MHz, two a dot. The processor counts its own machine cycles down to the next event; what it reads or writes
// in the hardware is told the cycle it does so at.
#pragma once
#include "blip.h"
#include "psg.h"

namespace gbx {

struct Gb;
struct GbRec;
struct Cable;

struct GbCpu {
    // bc, de and hl as one. The flags apart: Z is set when z is 0, n and c are 0 or 1, H is h's bit 4
    u32 a, bc, de, hl, sp, pc;
    u32 z, n, h, c;
    s64 budget;      // machine cycles to the next event
    u64 end;         // the time at which budget is 0
    u32 ahead;       // translated code: cycles of its block taken before their time
    u32 leave;       // something to look at before the next instruction
    u32 ime, ime_soon, halted, halt_bug;
    // the translated code's own (rec_gb.cpp)
    u32 raw, pad;
    u64 host[8];
};

enum { INT_VBLANK = 1, INT_STAT = 2, INT_TIMER = 4, INT_SERIAL = 8, INT_JOY = 16 };
enum { MBC_NONE, MBC_1, MBC_2, MBC_3, MBC_5, MBC_HUC1, MBC_7 };

struct GbState {
    GbCpu c;
    u8 hram[0x80];     // (FF80 on; the last, FFFF, is IE)
    u8 io[0x80];
    u8 oam[0xa0];
    alignas(256) u8 vram[2][0x2000];
    alignas(256) u8 wram[8][0x1000];
    alignas(256) u8 ram[0x20000];
    u8 bg_pal[64], obj_pal[64];
    u32 shift;         // a machine cycle is 1 << shift of time: 3, or 2 at the double speed
    // the cartridge
    u32 rom_lo, rom_hi, ram_bank;
    u8 mbc_low, mbc_high, mbc_mode, mbc_sel;
    bool ram_on;
    s64 rtc_base;      // the clock's zero, in the console's seconds
    bool rtc_halt, rtc_carry;
    s64 rtc_stopped;   // what it showed when stopped
    u8 rtc_latch[5];
    bool rtc_ready;
    // the timer
    u64 div_at;        // when the divider was 0
    u64 tima_at;       // TIMA is brought up to here
    // the picture
    u64 line_at;
    u32 line, phase, mode3;   // phase: 0 sprites' search, 1 drawing, 2 the rest
    u32 ly;
    bool lcd_on, stat_line, wy_hit, first_line;
    u32 win_line;
    int drawn;         // pixels of this line already drawn
    u32 n_spr;
    u8 spr[10];
    u64 frame_at;      // with the screen off: when a frame's time is over
    u64 frames;
    bool hdma_on;
    u32 hdma_src, hdma_dst;
    u64 serial_at;
    Psg psg;
    u32 keys;
    // a cartridge that feels how it is held: its sensor, and its memory of 128 words behind a line of single bits
    bool tilt_on, tilt_ready, ee_open;
    u16 tilt[2];       // as last taken
    u8 ee_lines;       // select, clock, in, out: as the program last set them
    u32 ee_in, ee_left, ee_word;
    // the link (cable.cpp); a state from before it has zeros
    u8 link_in;
    s64 clock_base;    // linked: the cartridge's clock goes by the machine's own time, from here on
    u64 clock_from;
};

struct Gb {
    GbState s;         // (first: the translated code finds the processor at the start)
    const u8 *rd[256]; // memory by its address's high byte, less the address; null: not plain
    u8 *wr[256];
    const u8 *rom = nullptr;
    u32 rom_size = 0, rom_banks = 0, ram_size = 0;
    float tilt_x = 0, tilt_y = 0;    // how far it leans, in g: to the right, and its top away
    int mbc = 0;
    bool cgb = false, has_rtc = false, battery = false, multi = false;
    u32 pic[2][144][160];
    int drawing = 0;
    struct {               // the line's sprites
        u8 colour[160];    // 0: none
        u8 pal[160];       // 0-7
        u8 behind[160];
    } sprites;
    struct Wide *wide = nullptr;     // (wide.h: more than the screen shows)
    bool skip_picture = false;
    bool save_dirty = false;
    u32 save_quiet = 0;
    s64 (*wall_clock)() = nullptr;
    Blip blip;
    GbRec *rec = nullptr;
    void (*after)(Gb &) = nullptr;  // (the PC runner's comparison)
    u64 n_interp = 0;
    u32 colours[32768];
    u32 shades[12];    // a Game Boy game's: background, the two sprite palettes
    bool frame_done = false;
    Cable *cable = nullptr;
    u32 cable_id = 0;
    u32 port_use = 0;  // what the game did with its port since somebody looked (cable.h, PORT_*)
    u64 stop = ~0ull;  // where to stop, between two events (gb_run_to)
    bool stopped = false;
};

// ---- gb.cpp
bool gb_init(Gb &g, const u8 *rom, u32 size);
void gb_reset(Gb &g);
void gb_frame(Gb &g);
void gb_turn(Gb &g, bool one);           // a part of it: to the next event, or an instruction
void gb_keys(Gb &g, u32 k);
void gb_mapped(Gb &g);                  // after a state is loaded
const u32 *gb_picture(const Gb &g);
int gb_audio(Gb &g, s16 *out, int most);
void gb_events(Gb &g, bool within = false);
void gb_resched(Gb &g);
void gb_map_rom(Gb &g);
std::vector<u8> gb_save_get(Gb &g);
void gb_save_set(Gb &g, const std::vector<u8> &v);
static inline u64 gb_now(const Gb &g) { return g.s.c.end - ((u64)(g.s.c.budget + (s64)g.s.c.ahead) << g.s.shift); }
void gb_irq(Gb &g, u32 what);
u32 gb_rd_slow(Gb &g, u32 a);           // (the cycle already counted)
void gb_wr_slow(Gb &g, u32 a, u32 v);
static inline u32 gb_rd(Gb &g, u32 a) {
    const u8 *p = g.rd[a >> 8];
    return __builtin_expect(p != nullptr, 1) ? p[a] : gb_rd_slow(g, a);
}
static inline void gb_wr(Gb &g, u32 a, u32 v) {
    u8 *p = g.wr[a >> 8];
    if (__builtin_expect(p != nullptr, 1)) p[a] = (u8)v;
    else gb_wr_slow(g, a, v);
}
void gb_ppu_write(Gb &g, u32 r, u8 v);
void gb_palettes(Gb &g, int how);       // a colour game's: 0 as they are, 1 as the console's own screen

// ---- gb_ppu.cpp
void gb_draw_to(Gb &g, int x);          // the present line's pixels before x
u32 gb_find_sprites(Gb &g);             // at the start of the drawing; returns how long that lasts, in dots

// ---- gb_cpu.cpp
void gb_step(Gb &g);
void gb_take_irq(Gb &g);
static inline u32 gb_f(const GbCpu &c) { return (c.z ? 0 : 0x80) | c.n << 6 | (c.h >> 4 & 1) << 5 | c.c << 4; }
static inline void gb_set_f(GbCpu &c, u32 f) { c.z = f & 0x80 ? 0 : 1, c.n = f >> 6 & 1, c.h = f >> 1 & 16, c.c = f >> 4 & 1; }
extern const u8 gb_length[256];

// ---- rec_gb.cpp
void rec_gb_open(Gb &g, const std::string &learned);
void rec_gb_close(Gb &g);
void rec_gb_here(Gb &g);  // from now on this thread runs it (rec.h, code_here)
bool rec_gb_run(Gb &g);
void rec_gb_mapped(Gb &g);
void rec_gb_stats(Gb &g);
void rec_gb_dump(Gb &g, u32 pc, const char *path);

}  // namespace gbx
