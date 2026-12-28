// The Game Boy's hardware: memory and the cartridge's banks, the timers, the picture's times, interrupts.
#include "gb.h"
#include "wide.h"
#include "cable.h"

#include <math.h>
#include <stdlib.h>

#include <algorithm>

namespace gbx {

// ---------------------------------------------------------------- memory
void gb_map_rom(Gb &g) {
    GbState &s = g.s;
    const u32 lo = s.rom_lo % g.rom_banks, hi = s.rom_hi % g.rom_banks;
    for (u32 p = 0; p < 0x40; p++) g.rd[p] = g.rom + lo * 0x4000, g.rd[0x40 + p] = g.rom + hi * 0x4000 - 0x4000;
    u8 *r = nullptr;
    if (s.ram_on && g.mbc != MBC_2 && g.mbc != MBC_7 && g.ram_size >= 0x2000 && s.mbc_sel < 8) r = s.ram + (s.ram_bank * 0x2000) % g.ram_size - 0xa000;
    for (u32 p = 0xa0; p < 0xc0; p++) g.rd[p] = r, g.wr[p] = nullptr;  // (writes are seen: the save has to be kept)
    rec_gb_mapped(g);
}
static void map_ram(Gb &g) {
    GbState &s = g.s;
    const u32 vb = g.cgb ? s.io[0x4f] & 1 : 0, wb = g.cgb ? std::max(1, s.io[0x70] & 7) : 1;
    for (u32 p = 0x80; p < 0xa0; p++) g.rd[p] = s.vram[vb] - 0x8000, g.wr[p] = s.vram[vb] - 0x8000;
    for (u32 p = 0xc0; p < 0xd0; p++) {
        g.rd[p] = g.wr[p] = s.wram[0] - 0xc000, g.rd[p + 0x20] = g.wr[p + 0x20] = s.wram[0] - 0xe000;
        g.rd[p + 0x10] = g.wr[p + 0x10] = s.wram[wb] - 0xd000;
        if (p + 0x30 < 0xfe) g.rd[p + 0x30] = g.wr[p + 0x30] = s.wram[wb] - 0xf000;
    }
    g.rd[0xfe] = g.rd[0xff] = nullptr, g.wr[0xfe] = g.wr[0xff] = nullptr;
}

static s64 clock_now(Gb &g) {
    const s64 wall = gb_clock(g);
    return g.s.rtc_halt ? g.s.rtc_stopped : wall - g.s.rtc_base;
}
static void clock_set(Gb &g, s64 v) {
    if (g.s.rtc_halt) g.s.rtc_stopped = v;
    else g.s.rtc_base = gb_clock(g) - v;
}
static void clock_read(Gb &g, u8 *r) {
    s64 t = clock_now(g);
    if (t < 0) t = 0;
    if (t >= 512ll * 86400) g.s.rtc_carry = true, t %= 512ll * 86400, clock_set(g, t);
    const u32 d = (u32)(t / 86400);
    r[0] = (u8)(t % 60), r[1] = (u8)(t / 60 % 60), r[2] = (u8)(t / 3600 % 24), r[3] = (u8)d;
    r[4] = (u8)((d >> 8 & 1) | (g.s.rtc_halt ? 0x40 : 0) | (g.s.rtc_carry ? 0x80 : 0));
}
static void clock_write(Gb &g, u32 which, u8 v) {
    u8 r[5];
    clock_read(g, r);
    if (which == 4) {
        const s64 t = clock_now(g);
        g.s.rtc_carry = v & 0x80;
        if (g.s.rtc_halt != !!(v & 0x40)) g.s.rtc_halt = v & 0x40, clock_set(g, t);
    }
    r[which] = v;
    clock_set(g, r[0] + 60ll * r[1] + 3600ll * r[2] + 86400ll * (r[3] | (r[4] & 1) << 8));
    g.save_dirty = true, g.save_quiet = 0;
}

// The cartridge with the sensor. Its memory (a 93LC56, words of 16 bits): a start bit, two of the order, eight of the place, then the data;
// each bit is taken when the clock rises
static void tilt_ee(Gb &g, u8 v) {
    GbState &s = g.s;
    const bool sel = v & 0x80, rise = (v & 0x40) && !(s.ee_lines & 0x40);
    u8 out = s.ee_lines & 1;
    if (!sel) {
        s.ee_in = s.ee_left = 0, out = 1;
    } else if (rise && s.ee_left) {
        const u32 order = s.ee_in >> 8 & 3, at = (s.ee_in & 127) * 2;
        if (order == 2) {  // reading
            out = s.ee_word >> 15 & 1, s.ee_word <<= 1;
            if (!--s.ee_left) s.ee_in = 0;
        } else {
            s.ee_word = s.ee_word << 1 | (v >> 1 & 1);
            if (!--s.ee_left) {
                if (s.ee_open) {
                    for (u32 i = order == 1 ? at : 0; i < (order == 1 ? at + 2 : 256); i += 2) st<u16>(s.ram + i, (u16)s.ee_word);
                    g.save_dirty = true, g.save_quiet = 0;
                }
                s.ee_in = 0, out = 1;
            }
        }
    } else if (rise && (s.ee_in || (v & 2))) {
        s.ee_in = s.ee_in << 1 | (v >> 1 & 1);
        if (s.ee_in & 0x400) {  // the whole order is in
            const u32 order = s.ee_in >> 8 & 3, at = (s.ee_in & 127) * 2, more = s.ee_in >> 6 & 3;
            s.ee_word = 0;
            if (order == 2) s.ee_word = ld<u16>(s.ram + at), s.ee_left = 16, out = 0;
            else if (order == 1 || (order == 0 && more == 1)) s.ee_left = 16;
            else {
                if (order == 0 && (more == 0 || more == 3)) s.ee_open = more == 3;
                else if (s.ee_open) {
                    memset(s.ram + (order == 3 ? at : 0), 0xff, order == 3 ? 2 : 256);
                    g.save_dirty = true, g.save_quiet = 0;
                }
                s.ee_in = 0, out = 1;
            }
        }
    }
    s.ee_lines = (v & 0xc2) | out;
}
static u32 tilt_read(Gb &g, u32 a) {
    const GbState &s = g.s;
    if (!s.tilt_on || a >= 0xb000) return 0xff;
    switch (a >> 4 & 15) {
    case 2: return s.tilt[0] & 0xff;
    case 3: return s.tilt[0] >> 8;
    case 4: return s.tilt[1] & 0xff;
    case 5: return s.tilt[1] >> 8;
    case 6: return 0;
    case 8: return s.ee_lines;
    }
    return 0xff;
}
static void tilt_write(Gb &g, u32 a, u8 v) {
    GbState &s = g.s;
    if (!s.tilt_on || a >= 0xb000) return;
    const u32 r = a >> 4 & 15;
    if (r == 0 && v == 0x55) s.tilt[0] = s.tilt[1] = 0x8000, s.tilt_ready = true;
    else if (r == 1 && v == 0xaa && s.tilt_ready) {
        s.tilt[0] = (u16)(0x81d0 - (int)(std::clamp(g.tilt_x, -2.0f, 2.0f) * 0x70));
        s.tilt[1] = (u16)(0x81d0 + (int)(std::clamp(g.tilt_y, -2.0f, 2.0f) * 0x70));
        s.tilt_ready = false;
    } else if (r == 8) {
        tilt_ee(g, v);
    }
}

static u32 cart_ram_read(Gb &g, u32 a) {
    GbState &s = g.s;
    if (!s.ram_on) return 0xff;
    if (g.mbc == MBC_7) return tilt_read(g, a);
    if (g.mbc == MBC_2) return s.ram[a & 0x1ff] | 0xf0;
    if (g.mbc == MBC_3 && s.mbc_sel >= 8) return s.mbc_sel < 13 ? s.rtc_latch[s.mbc_sel - 8] : 0xff;
    if (!g.ram_size) return 0xff;
    return s.ram[((a & 0x1fff) + s.ram_bank * 0x2000) % g.ram_size];
}
static void cart_ram_write(Gb &g, u32 a, u8 v) {
    GbState &s = g.s;
    if (!s.ram_on) return;
    if (g.mbc == MBC_7) return tilt_write(g, a, v);
    if (g.mbc == MBC_3 && s.mbc_sel >= 8) {
        if (s.mbc_sel < 13) clock_write(g, s.mbc_sel - 8, v);
        return;
    }
    if (g.mbc == MBC_2) s.ram[a & 0x1ff] = v & 15;
    else if (g.ram_size) s.ram[((a & 0x1fff) + s.ram_bank * 0x2000) % g.ram_size] = v;
    g.save_dirty = true, g.save_quiet = 0;
}
static void mbc_write(Gb &g, u32 a, u8 v) {
    GbState &s = g.s;
    switch (g.mbc) {
    case MBC_NONE: return;
    case MBC_1:
    case MBC_HUC1:
        if (a < 0x2000) s.ram_on = g.mbc == MBC_HUC1 || (v & 15) == 10;
        else if (a < 0x4000) s.mbc_low = v & (g.mbc == MBC_HUC1 ? 63 : 31);
        else if (a < 0x6000) s.mbc_high = v & 3;
        else s.mbc_mode = v & 1;
        if (g.mbc == MBC_HUC1) {
            s.rom_hi = std::max<u32>(1, s.mbc_low), s.ram_bank = s.mbc_high;
        } else {
            const u32 low = s.mbc_low ? s.mbc_low : 1, sh = g.multi ? 4 : 5;
            s.rom_hi = (g.multi ? low & 15 : low) | s.mbc_high << sh;
            s.rom_lo = s.mbc_mode ? s.mbc_high << sh : 0;
            s.ram_bank = s.mbc_mode ? s.mbc_high : 0;
        }
        break;
    case MBC_2:
        if (a >= 0x4000) return;
        if (a & 0x100) s.rom_hi = v & 15 ? v & 15 : 1;
        else s.ram_on = (v & 15) == 10;
        break;
    case MBC_3:
        if (a < 0x2000) s.ram_on = (v & 15) == 10;
        else if (a < 0x4000) s.rom_hi = v ? v : 1;
        else if (a < 0x6000) s.mbc_sel = v & 15, s.ram_bank = v & 7;
        else {
            if (s.rtc_ready && v == 1 && g.has_rtc) clock_read(g, s.rtc_latch);
            s.rtc_ready = v == 0;
            return;
        }
        break;
    case MBC_5:
        if (a < 0x2000) s.ram_on = (v & 15) == 10;
        else if (a < 0x3000) s.rom_hi = (s.rom_hi & 256) | v;
        else if (a < 0x4000) s.rom_hi = (s.rom_hi & 255) | (v & 1) << 8;
        else if (a < 0x6000) s.ram_bank = v & 15;
        else return;
        break;
    case MBC_7:
        if (a < 0x2000) s.ram_on = (v & 15) == 10;
        else if (a < 0x4000) s.rom_hi = v & 127;
        else if (a < 0x6000) s.tilt_on = v == 0x40;
        else return;
        break;
    }
    gb_map_rom(g);
    s.c.leave = 1;  // (the code running may be another now)
}

// ---------------------------------------------------------------- the timer
static u64 cpu_clock(const Gb &g, u64 t) { return (t - g.s.div_at) >> (g.s.shift - 2); }  // the divider's 4 (or 8) MHz count
static int tac_shift(u8 tac) {
    static const u8 k[4] = {10, 4, 6, 8};
    return k[tac & 3];
}
static void timer_sync(Gb &g, u64 now) {
    GbState &s = g.s;
    if (s.io[7] & 4) {
        const int sh = tac_shift(s.io[7]);
        u64 n = (cpu_clock(g, now) >> sh) - (cpu_clock(g, s.tima_at) >> sh);
        while (n) {
            const u64 left = 256 - s.io[5];
            if (n < left) {
                s.io[5] = (u8)(s.io[5] + n);
                break;
            }
            n -= left;
            s.io[5] = s.io[6];
            gb_irq(g, INT_TIMER);
        }
    }
    s.tima_at = now;
}
static u64 timer_end(const Gb &g) {
    const GbState &s = g.s;
    if (!(s.io[7] & 4)) return ~0ull;
    const int sh = tac_shift(s.io[7]);
    const u64 at = ((cpu_clock(g, s.tima_at) >> sh) + 256 - s.io[5]) << sh;
    return s.div_at + (at << (s.shift - 2));
}

// ---------------------------------------------------------------- the picture's times
static void stat_check(Gb &g) {
    GbState &s = g.s;
    const u8 st = s.io[0x41];
    bool on = false;
    if (s.lcd_on) {
        const bool blank = s.line >= 144;
        on = ((st & 0x40) && s.ly == s.io[0x45]) || ((st & 0x10) && blank) || ((st & 8) && !blank && s.phase == 2) ||
             ((st & 0x20) && !blank && s.phase == 0 && !s.first_line);
    }
    if (on && !s.stat_line) gb_irq(g, INT_STAT);
    s.stat_line = on;
}
static u64 ppu_next(const Gb &g) {
    const GbState &s = g.s;
    if (!s.lcd_on) return s.frame_at;
    if (s.line < 144) return s.line_at + 2 * (s.phase == 0 ? 80 : s.phase == 1 ? 80 + s.mode3 : 456);
    if (s.line == 153 && s.phase == 0) return s.line_at + 8;
    return s.line_at + 912;
}
static void end_frame(Gb &g) {
    g.frame_done = true;
    g.s.frames++;
    if (!g.skip_picture) {
        g.drawing ^= 1;
        if (g.wide) g.wide->frame(g, gb_picture(g));
    }
}
static u32 hdma_block(Gb &g) {
    GbState &s = g.s;
    for (int i = 0; i < 16; i++, s.hdma_src++, s.hdma_dst++)
        s.vram[s.io[0x4f] & 1][s.hdma_dst & 0x1fff] = (u8)(s.hdma_src >= 0xfe00 ? 0xff : gb_rd(g, s.hdma_src & 0xffff));
    return s.shift == 3 ? 8 : 16;
}
static void ppu_event(Gb &g) {
    GbState &s = g.s;
    if (!s.lcd_on) {
        s.frame_at += 2 * 70224;
        if (!g.skip_picture)
            for (auto &row : g.pic[g.drawing])
                for (u32 &p : row) p = g.cgb ? g.colours[0x7fff] : g.shades[0];
        return end_frame(g);
    }
    if (s.line < 144 && s.phase == 0) {
        s.phase = 1;
        s.mode3 = gb_find_sprites(g);
    } else if (s.line < 144 && s.phase == 1) {
        gb_draw_to(g, 160);
        const u8 lcdc = s.io[0x40];
        if ((lcdc & 0x20) && s.wy_hit && s.io[0x4b] < 167) s.win_line++;
        s.phase = 2;
        if (s.hdma_on) {
            s.c.budget -= hdma_block(g);
            if (s.io[0x55]-- == 0) s.hdma_on = false, s.io[0x55] = 0xff;
        }
    } else if (s.line == 153 && s.phase == 0) {
        s.phase = 1, s.ly = 0;
    } else {
        s.line_at += 912, s.phase = 0, s.first_line = false;
        s.line = s.line == 153 ? 0 : s.line + 1;
        s.ly = s.line;
        if (s.line == 0) s.wy_hit = false, s.win_line = 0;
        if (s.line == 144) {
            gb_irq(g, INT_VBLANK);
            if ((s.io[0x41] & 0x20) && !s.stat_line) gb_irq(g, INT_STAT);
            end_frame(g);
        }
    }
    stat_check(g);
}

// a change of what the picture is made with: the line drawn so far keeps the old
static void ppu_changing(Gb &g) {
    GbState &s = g.s;
    if (!s.lcd_on || s.line >= 144 || s.phase != 1) return;
    const s64 dot = (s64)(gb_now(g) - s.line_at) / 2 - 80;
    gb_draw_to(g, (int)std::max<s64>(0, dot - 12 - (s.io[0x43] & 7)));
}

void gb_ppu_write(Gb &g, u32 r, u8 v) {
    GbState &s = g.s;
    ppu_changing(g);
    const u8 old = s.io[r];
    s.io[r] = v;
    if (r == 0x40) {
        if ((old ^ v) & 0x80) {
            const u64 now = gb_now(g);
            s.lcd_on = v & 0x80;
            s.line = s.ly = 0, s.phase = 0, s.win_line = 0, s.wy_hit = false;
            if (s.lcd_on) s.line_at = now, s.first_line = true;
            else s.frame_at = now + 2 * 70224, s.stat_line = false;
            stat_check(g);
            gb_resched(g);
        }
    } else if (r == 0x41) {
        s.io[r] = v & 0x78;
        if (!g.cgb) {  // (the first console, writing it: for a moment all are asked for)
            s.io[r] = 0x58;
            stat_check(g);
            s.io[r] = v & 0x78;
        }
        stat_check(g);
    } else if (r == 0x45) {
        stat_check(g);
    }
}

// ---------------------------------------------------------------- the hardware's registers
u32 gb_rd_slow(Gb &g, u32 a) {
    GbState &s = g.s;
    if (a < 0xc000) return a >= 0xa000 ? cart_ram_read(g, a) : 0xff;
    if (a < 0xff00) return a < 0xfea0 ? s.oam[a - 0xfe00] : 0xff;
    if (a >= 0xff80) return s.hram[a - 0xff80];
    if (s.c.budget < 0) gb_events(g, true);
    const u32 r = a & 0x7f;
    if (r >= 0x10 && r < 0x40) {
        s.psg.run(gb_now(g), g.blip);
        return s.psg.read(r - 0x10);
    }
    switch (r) {
    case 0x00: {
        u8 v = s.io[0] & 0x30, in = 0;
        if (!(v & 0x10)) in |= s.keys >> 4 & 15;
        if (!(v & 0x20)) in |= s.keys & 15;
        return 0xc0 | v | (~in & 15);
    }
    case 0x01: return s.io[1];
    case 0x02: return s.io[2] | (g.cgb ? 0x7c : 0x7e);
    case 0x04: return cpu_clock(g, gb_now(g)) >> 8 & 255;
    case 0x05: timer_sync(g, gb_now(g)); return s.io[5];
    case 0x06: return s.io[6];
    case 0x07: return s.io[7] | 0xf8;
    case 0x0f: return s.io[15] | 0xe0;
    case 0x41: {
        const u32 mode = !s.lcd_on ? 0 : s.line >= 144 ? 1 : s.phase == 0 ? (s.first_line ? 0 : 2) : s.phase == 1 ? 3 : 0;
        return 0x80 | s.io[0x41] | mode | (s.lcd_on && s.ly == s.io[0x45] ? 4 : 0);
    }
    case 0x44: return s.ly;
    case 0x40: case 0x42: case 0x43: case 0x45: case 0x46: case 0x47: case 0x48: case 0x49: case 0x4a: case 0x4b: return s.io[r];
    }
    if (g.cgb) switch (r) {
        case 0x4d: return s.io[r] | 0x7e;
        case 0x4f: return s.io[r] | 0xfe;
        case 0x55: return s.io[r];
        case 0x56: return 0x3e;
        case 0x68: case 0x6a: return s.io[r] | 0x40;
        case 0x69: return s.bg_pal[s.io[0x68] & 63];
        case 0x6b: return s.obj_pal[s.io[0x6a] & 63];
        case 0x70: return s.io[r] | 0xf8;
        }
    return 0xff;
}

void gb_wr_slow(Gb &g, u32 a, u32 v) {
    GbState &s = g.s;
    if (a < 0x8000) return mbc_write(g, a, (u8)v);
    if (a < 0xc000) return cart_ram_write(g, a, (u8)v);
    if (a < 0xff00) {
        if (a >= 0xfe00 && a < 0xfea0) s.oam[a - 0xfe00] = (u8)v;
        return;
    }
    if (a >= 0xff80) {
        s.hram[a - 0xff80] = (u8)v;
        if (a == 0xffff && s.c.ime && (v & s.io[15] & 31)) s.c.leave = 1;
        return;
    }
    if (s.c.budget < 0) gb_events(g, true);
    const u32 r = a & 0x7f;
    const u64 now = gb_now(g);
    if (r >= 0x10 && r < 0x40) {
        s.psg.run(now, g.blip);
        return s.psg.write(r - 0x10, (u8)v, g.blip);
    }
    switch (r) {
    case 0x00: s.io[0] = v & 0x30; return;
    case 0x01: s.io[1] = (u8)v; return;
    case 0x02:
        return gb_serial_write(g, (u8)v, now);
    case 0x04:
        timer_sync(g, now);
        if ((s.io[7] & 4) && (cpu_clock(g, now) >> (tac_shift(s.io[7]) - 1) & 1)) {  // (the bit it counts falls)
            if (++s.io[5] == 0) s.io[5] = s.io[6], gb_irq(g, INT_TIMER);
        }
        s.div_at = s.tima_at = now;
        return gb_resched(g);
    case 0x05: timer_sync(g, now); s.io[5] = (u8)v; return gb_resched(g);
    case 0x06: timer_sync(g, now); s.io[6] = (u8)v; return;
    case 0x07: timer_sync(g, now); s.io[7] = v & 7; return gb_resched(g);
    case 0x0f:
        s.io[15] = v & 31;
        if (s.c.ime && (v & s.hram[0x7f] & 31)) s.c.leave = 1;
        return;
    case 0x46: {
        s.io[0x46] = (u8)v;
        const u32 from = (v >= 0xe0 ? v - 0x20 : v) << 8;
        for (u32 i = 0; i < 0xa0; i++) s.oam[i] = (u8)gb_rd(g, from + i);
        return;
    }
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x45: case 0x47: case 0x48: case 0x49: case 0x4a: case 0x4b: return gb_ppu_write(g, r, (u8)v);
    }
    if (!g.cgb) return;
    switch (r) {
    case 0x4d: s.io[r] = (s.io[r] & 0x80) | (v & 1); return;
    case 0x4f: s.io[r] = v & 1; return map_ram(g);
    case 0x70: s.io[r] = v & 7; return map_ram(g);
    case 0x51: s.hdma_src = (s.hdma_src & 0xf0) | v << 8; return;
    case 0x52: s.hdma_src = (s.hdma_src & 0xff00) | (v & 0xf0); return;
    case 0x53: s.hdma_dst = (s.hdma_dst & 0xf0) | (v & 31) << 8; return;
    case 0x54: s.hdma_dst = (s.hdma_dst & 0x1f00) | (v & 0xf0); return;
    case 0x55:
        if (s.hdma_on && !(v & 0x80)) {
            s.hdma_on = false, s.io[r] |= 0x80;
            return;
        }
        if (v & 0x80) {
            s.hdma_on = true, s.io[r] = v & 0x7f;
            if (!s.lcd_on) {
                hdma_block(g);
                if (s.io[r]-- == 0) s.hdma_on = false, s.io[r] = 0xff;
            }
            return;
        }
        for (u32 n = (v & 0x7f) + 1; n; n--) s.c.budget -= hdma_block(g);
        s.io[r] = 0xff;
        s.c.leave = 1;
        return;
    case 0x68: case 0x6a: s.io[r] = v & 0xbf; return;
    case 0x69: case 0x6b: {
        ppu_changing(g);
        u8 &at = s.io[r - 1];
        (r == 0x69 ? s.bg_pal : s.obj_pal)[at & 63] = (u8)v;
        if (at & 0x80) at = 0x80 | ((at + 1) & 63);
        return;
    }
    }
}

// ---------------------------------------------------------------- events
void gb_irq(Gb &g, u32 what) {
    g.s.io[15] |= (u8)what;
    if (g.s.c.ime && (g.s.hram[0x7f] & what)) g.s.c.leave = 1;
}

static u64 next_event(const Gb &g) {
    u64 at = std::min(ppu_next(g), timer_end(g));
    if (g.s.serial_at) at = std::min(at, g.s.serial_at);
    return std::min(at, g.stop);
}
void gb_resched(Gb &g) {
    GbCpu &c = g.s.c;
    const u64 at = next_event(g), now = gb_now(g);
    const s64 left = at <= now ? 0 : (s64)((at - now + (1u << g.s.shift) - 1) >> g.s.shift);  // whole machine cycles
    const s64 b = left - (s64)c.ahead;
    if (b < c.budget) c.leave = 1;
    c.budget = b;
    c.end = now + ((u64)left << g.s.shift);
}

// (within: an instruction is at the bus now. It sees what happened before this cycle, and what happens in it only after, so that it
// reads the same wherever its turn ends)
void gb_events(Gb &g, bool within) {
    GbState &s = g.s;
    for (;;) {
        const u64 now = gb_now(g) - (within ? 1u << s.shift : 0), p = ppu_next(g), t = timer_end(g);
        const u64 at = std::min({p, t, s.serial_at ? s.serial_at : ~(u64)0});
        if (at > now) {  // (what is due by now happens first, wherever the turn ends)
            g.stopped |= !within && g.stop <= now;
            break;
        }
        if (at == p) ppu_event(g);
        else if (at == t) timer_sync(g, at);
        else gb_serial_over(g);
    }
    gb_resched(g);
}

// ---------------------------------------------------------------- a frame, the buttons, starting
void gb_turn(Gb &g, bool one) {
    GbState &s = g.s;
    GbCpu &c = s.c;
    if (c.budget <= 0) return gb_events(g);
    const u32 due = s.hram[0x7f] & s.io[15] & 31;
    if (c.halted) {
        if (!due) {
            c.budget = 0;
            return;
        }
        c.halted = 0;
    }
    c.leave = 0;
    if (c.ime && due) return gb_take_irq(g);
    if (c.ime_soon) {  // (an instruction first)
        c.ime_soon = 0, c.ime = 1;
        gb_step(g), g.n_interp++;
    } else if (one) {
        gb_step(g);
    } else if (!rec_gb_run(g)) {
        while (c.budget > 0 && !c.leave) gb_step(g), g.n_interp++;
    }
    if (g.after && !one) g.after(g);
}
void gb_frame(Gb &g) {
    g.frame_done = false;
    while (!g.frame_done) gb_turn(g, false);
    if (g.save_dirty) g.save_quiet++;
}

void gb_run_to(Gb &g, u64 t) {
    g.stop = t, g.stopped = false;
    gb_resched(g);
    while (!g.stopped) {
        gb_turn(g, false);
        if (!g.frame_done) continue;
        g.frame_done = false;
        if (g.save_dirty) g.save_quiet++;
    }
    g.stop = ~0ull;
}

void gb_keys(Gb &g, u32 k) {
    if ((k & (K_LEFT | K_RIGHT)) == (K_LEFT | K_RIGHT)) k &= ~(K_LEFT | K_RIGHT);
    if ((k & (K_UP | K_DOWN)) == (K_UP | K_DOWN)) k &= ~(K_UP | K_DOWN);
    if (k & ~g.s.keys & 255) gb_irq(g, INT_JOY);
    g.s.keys = k & 255;
}

const u32 *gb_picture(const Gb &g) { return g.pic[g.drawing ^ 1][0]; }
int gb_audio(Gb &g, s16 *out, int most) {
    const u64 now = gb_now(g);
    g.s.psg.run(now, g.blip);
    return g.blip.read(now, out, most, 34);
}

void gb_palettes(Gb &g, int how) {
    for (u32 c = 0; c < 32768; c++) {
        const u32 r = c & 31, gr = c >> 5 & 31, b = c >> 10 & 31;
        u32 R = r << 3 | r >> 2, G = gr << 3 | gr >> 2, B = b << 3 | b >> 2;
        if (how == 1) {  // the Color's screen: its primaries spill into each other
            const double lr = pow(r / 31.0, 1.8), lg = pow(gr / 31.0, 1.8), lb = pow(b / 31.0, 1.8);
            auto out = [](double v) { return (u32)lround(255 * pow(std::clamp(v, 0.0, 1.0), 1 / 2.0)); };
            R = out(0.82 * lr + 0.18 * lg), G = out(0.06 * lr + 0.74 * lg + 0.2 * lb), B = out(0.1 * lr + 0.12 * lg + 0.78 * lb);
        }
        g.colours[c] = R | G << 8 | B << 16 | 0xff000000u;
    }
}

bool gb_init(Gb &g, const u8 *rom, u32 size) {
    memset(&g.s, 0, sizeof g.s);
    g.rom = rom, g.rom_size = size;
    g.rom_banks = std::max<u32>(2, size / 0x4000);
    if (size < 0x8000) return log("[cart] too small to be a game\n"), false;
    const u8 type = rom[0x147];
    g.cgb = rom[0x143] & 0x80;
    g.has_rtc = type == 0x0f || type == 0x10;
    g.battery = false;
    for (u8 t : {0x03, 0x06, 0x09, 0x0d, 0x0f, 0x10, 0x13, 0x1b, 0x1e, 0x22, 0xff}) g.battery |= t == type;
    if (type == 0 || type == 8 || type == 9) g.mbc = MBC_NONE;
    else if (type <= 3) g.mbc = MBC_1;
    else if (type == 5 || type == 6) g.mbc = MBC_2;
    else if (type >= 0x0f && type <= 0x13) g.mbc = MBC_3;
    else if (type >= 0x19 && type <= 0x1e) g.mbc = MBC_5;
    else if (type == 0x22) g.mbc = MBC_7;
    else if (type == 0xff) g.mbc = MBC_HUC1;
    else return log("[cart] a cartridge of kind %02x: not known yet\n", type), false;
    static const u32 sizes[6] = {0, 0x800, 0x2000, 0x8000, 0x20000, 0x10000};
    g.ram_size = g.mbc == MBC_2 ? 0x200 : g.mbc == MBC_7 ? 256 : rom[0x149] < 6 ? sizes[rom[0x149]] : 0;
    // several games in one (their own headers at every 256 KB): the second register starts a bit lower
    g.multi = g.mbc == MBC_1 && size == 0x100000 && !memcmp(rom + 0x104, rom + 0x40104, 48);
    log("[cart] %s, kind %02x, %u KB, %u KB of memory%s%s\n", g.cgb ? "Game Boy Color" : "Game Boy", type, size >> 10, g.ram_size >> 10,
        g.battery ? ", kept" : "", g.has_rtc ? "; it has a clock" : "");
    memset(g.s.ram, 0xff, sizeof g.s.ram);
    g.s.rtc_base = g.wall_clock ? g.wall_clock() : 0;
    gb_palettes(g, 0);
    static const u32 grey[4] = {0xffffffff, 0xffa9a9a9, 0xff545454, 0xff000000};
    for (int i = 0; i < 12; i++) g.shades[i] = grey[i & 3];
    gb_reset(g);
    return true;
}

void gb_reset(Gb &g) {
    const std::vector<u8> ram(g.s.ram, g.s.ram + sizeof g.s.ram);
    const s64 base = g.s.rtc_base, stopped = g.s.rtc_stopped;
    const bool halt = g.s.rtc_halt, carry = g.s.rtc_carry;
    memset(&g.s, 0, sizeof g.s);
    GbState &s = g.s;
    memcpy(s.ram, ram.data(), ram.size());
    s.rtc_base = base, s.rtc_stopped = stopped, s.rtc_halt = halt, s.rtc_carry = carry;
    s.shift = 3;
    s.rom_hi = 1;
    s.c.end = 1u << 20, s.c.budget = 0;  // (some way from 0: the divider has a past)
    const u64 now = gb_now(g);
    s.div_at = now - (g.cgb ? 0x1ea0 : 0xabcc) * 2, s.tima_at = now;
    GbCpu &c = s.c;
    c.pc = 0x100, c.sp = 0xfffe;
    if (g.cgb) c.a = 0x11, gb_set_f(c, 0x80), c.bc = 0, c.de = 0xff56, c.hl = 0x000d;
    else c.a = 1, gb_set_f(c, 0xb0), c.bc = 0x13, c.de = 0xd8, c.hl = 0x14d;
    memset(s.bg_pal, 0xff, sizeof s.bg_pal), memset(s.obj_pal, 0xff, sizeof s.obj_pal);
    s.io[0] = 0x30, s.io[15] = 1;
    s.io[0x47] = 0xfc, s.io[0x48] = s.io[0x49] = 0xff, s.io[0x55] = 0xff;
    // the maker's name on the screen, from the cartridge's own header, as the console leaves it
    for (u32 i = 0; i < 96; i++) {
        const u8 n = i & 1 ? g.rom[0x104 + i / 2] & 15 : g.rom[0x104 + i / 2] >> 4;
        u8 v = 0;
        for (int b = 0; b < 4; b++)
            if (n >> b & 1) v |= (u8)(3 << (2 * b));
        s.vram[0][0x10 + i * 4] = s.vram[0][0x12 + i * 4] = v;
    }
    for (u32 i = 0; i < 12; i++) s.vram[0][0x1904 + i] = (u8)(i + 1), s.vram[0][0x1924 + i] = (u8)(i + 13);
    s.psg.reset(false, g.cgb, 1, now);
    g.blip.reset(8388608.0, now);
    gb_map_rom(g);
    map_ram(g);
    const u8 snd[][2] = {{0x26, 0x80}, {0x24, 0x77}, {0x25, 0xf3}, {0x11, 0x80}, {0x12, 0xf3}};
    for (auto &w : snd) gb_wr_slow(g, 0xff00 | w[0], w[1]);
    s.io[0x40] = 0x91, s.lcd_on = true, s.line = 144, s.ly = 144, s.line_at = now, s.phase = 0;
    gb_resched(g);
    c.leave = 0;
}

void gb_mapped(Gb &g) {
    gb_map_rom(g);
    map_ram(g);
    g.blip.reset(8388608.0, gb_now(g));
    memset(g.s.psg.out, 0, sizeof g.s.psg.out);
    g.s.psg.mix(g.blip);
}

// the save: the memory, then (as other programs write it) the clock: its ten registers and the time they were kept at
std::vector<u8> gb_save_get(Gb &g) {
    std::vector<u8> v(g.s.ram, g.s.ram + g.ram_size);
    if (!g.has_rtc) return v;
    u8 r[5];
    clock_read(g, r);
    u8 t[48] = {};
    for (int i = 0; i < 5; i++) t[i * 4] = r[i], t[20 + i * 4] = g.s.rtc_latch[i];
    st<s64>(t + 40, gb_clock(g));
    v.insert(v.end(), t, t + 48);
    return v;
}
void gb_save_set(Gb &g, const std::vector<u8> &v) {
    if (v.empty()) return;
    memcpy(g.s.ram, v.data(), std::min<size_t>(v.size(), std::min<size_t>(g.ram_size, sizeof g.s.ram)));
    if (!g.has_rtc || v.size() < g.ram_size + 44) return;
    const u8 *t = v.data() + g.ram_size;
    const bool wide = v.size() >= g.ram_size + 48;
    const s64 then = wide ? ld<s64>(t + 40) : ld<u32>(t + 40);
    const s64 shown = t[0] + 60ll * t[4] + 3600ll * t[8] + 86400ll * (t[12] | (t[16] & 1) << 8);
    for (int i = 0; i < 5; i++) g.s.rtc_latch[i] = t[20 + i * 4];
    g.s.rtc_carry = t[16] & 0x80, g.s.rtc_halt = t[16] & 0x40;
    if (g.s.rtc_halt) g.s.rtc_stopped = shown;
    else g.s.rtc_base = then - shown;
}

}  // namespace gbx
