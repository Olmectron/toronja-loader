// The Advance's memory as its processor sees it: the page table and what each access costs, the hardware's registers, DMA and the timers.
#include "gba.h"
#include "cable.h"

#include <algorithm>

namespace gbx {

// ---------------------------------------------------------------- waits, and the page table
static const u8 k_first[4] = {4, 3, 2, 8};

void gba_costs(Gba &g) {
    auto cart = [](u16 w, int k, u32 &n, u32 &s) {  // waits of the cartridge's three windows
        static const u8 second[3][2] = {{2, 1}, {4, 1}, {8, 1}};
        n = 1 + k_first[w >> (2 + 3 * k) & 3], s = 1 + second[k][w >> (4 + 3 * k) & 1];
    };
    const u16 live = ld<u16>(g.s.io + 0x204);
    static const u8 d16[8] = {1, 1, 3, 1, 1, 1, 1, 1}, d32[8] = {1, 1, 6, 1, 1, 2, 2, 1};
    for (int r = 0; r < 16; r++) {
        u32 fs[2], fn[2];  // fetching the next instruction in order, and after a jump: ARM, Thumb
        bool ahead = false;
        if (r < 8) {
            g.data16[r] = d16[r], g.data32[r] = d32[r];
            fs[0] = fn[0] = d32[r], fs[1] = fn[1] = d16[r];
        } else if (r < 14) {
            u32 n, s;
            cart(g.rom_waits, (r - 8) / 2, n, s);
            g.data16[r] = n, g.data32[r] = n + s;
            fs[1] = s, fn[1] = n, fs[0] = 2 * s, fn[0] = n + s;
            ahead = g.rom_waits & 0x4000;
        } else {
            g.data16[r] = g.data32[r] = 1 + k_first[live & 3];
            fs[0] = fn[0] = fs[1] = fn[1] = g.data16[r];
        }
        for (int t = 0; t < 2; t++) {
            u8 *c = g.cost[r][t];
            // (the cartridge is read ahead while the processor is busy elsewhere: those cycles come off the next fetch)
            auto with = [&](u32 busy, u32 extra) { return (u8)(fs[t] + extra - (ahead ? std::min(busy, fs[t] - (t ? 1 : 2)) : 0)); };
            c[C_PLAIN] = (u8)fs[t];
            c[C_SHIFTREG] = with(1, 1);
            c[C_MUL] = with(2, 2);
            c[C_LOAD] = with(2, 1);
            c[C_STORE] = with(1, ahead ? 0 : fn[t] - fs[t]);
            c[C_SWAP] = with(3, 1);
            g.refill[r][t] = (u8)(fn[t] + fs[t]);
        }
    }
    if (g.exact) memset(g.data16, 0, sizeof g.data16), memset(g.data32, 0, sizeof g.data32), x_costs(g);  // (it takes its own)
    // the cartridge's pages
    const u32 pages = std::min<u32>((g.rom_size + 1023) >> 10, 1u << 15);
    for (u32 r = 8; r < 14; r++) {
        const u64 tag = g.data16[r] | g.data32[r] << 4;
        const u32 at = r << (24 - k_page);
        for (u32 i = (r & 1) << 14, k = 0; k < 1u << 14; i++, k++) g.rdp[at + k] = i < pages ? (u64)(uintptr_t)(g.rom + (i << 10)) | tag : 0;
    }
    if (g.has_rtc && (g.s.gpio_ctrl & 1)) g.rdp[0x08000000 >> k_page] = 0;
    if (g.s.save_kind == SAVE_EEPROM)
        for (u32 a = g.rom_size > 0x1000000 ? 0x0dffff00 : 0x0d000000; a < 0x0e000000; a += 1024) g.rdp[a >> k_page] = 0;
}

void gba_map(Gba &g) {
    auto host = [](const u8 *p) { return (u64)(uintptr_t)p; };
    auto tag = [&](int r) { return (u64)(g.data16[r] | g.data32[r] << 4); };
    memset(g.rdp, 0, 0x10000000 >> k_page << 3), memset(g.wrp, 0, 0x10000000 >> k_page << 3);
    gba_costs(g);
    for (u32 i = 0; i < 1u << 14; i++) {
        const u64 e = host(g.s.ewram + (i << 10 & 0x3ffff)) | tag(2), w = host(g.s.iwram + (i << 10 & 0x7fff)) | tag(3);
        g.rdp[(0x02000000 >> k_page) + i] = e, g.wrp[(0x02000000 >> k_page) + i] = e;
        g.rdp[(0x03000000 >> k_page) + i] = w, g.wrp[(0x03000000 >> k_page) + i] = w;
        const u64 p = host(g.s.pal) | tag(5), o = host(g.s.oam) | tag(7);
        u32 v = i << 10 & 0x1ffff;
        if (v >= 0x18000) v -= 0x8000;
        const u64 x = host(g.s.vram + v) | tag(6);
        g.rdp[(0x05000000 >> k_page) + i] = p, g.wrp[(0x05000000 >> k_page) + i] = p | k_no_byte;
        g.rdp[(0x06000000 >> k_page) + i] = x, g.wrp[(0x06000000 >> k_page) + i] = x | k_no_byte;
        g.rdp[(0x07000000 >> k_page) + i] = o, g.wrp[(0x07000000 >> k_page) + i] = o | k_no_byte;
    }
}

const u8 *gba_code(Gba &g, u32 a) {
    if (a < 0x4000) return g.bios + a;
    const u32 r = a >> 24;
    if (r == 2) return g.s.ewram + (a & 0x3ffff);
    if (r == 3) return g.s.iwram + (a & 0x7fff);
    if (r >= 8 && r < 14) return (a & 0x1ffffff) + 4 <= g.rom_size ? g.rom + (a & 0x1ffffff) : nullptr;
    if (r == 6) return g.s.vram + ((a & 0x1ffff) >= 0x18000 ? (a & 0x1ffff) - 0x8000 : (a & 0x1ffff));
    return nullptr;
}

// what the bus still holds: the last instruction fetched
static u32 open_bus(Gba &g) {
    const ArmCpu &c = g.s.c;
    if (c.cpsr & T_BIT) {
        const u8 *p = gba_code(g, c.r[15] + 2);
        return p ? ld<u16>(p) * 0x10001u : 0;
    }
    const u8 *p = gba_code(g, c.r[15] + 4);
    return p ? ld<u32>(p) : 0;
}

// ---------------------------------------------------------------- the timers
static const u8 k_scale_of[4] = {0, 6, 8, 10};
static bool cascades(const Gba &g, int t) { return t && (g.s.timer[t].ctrl & 4); }

u32 gba_timer_count(Gba &g, int t, u64 now) {
    const GbaTimer &m = g.s.timer[t];
    if (!(m.ctrl & 0x80) || cascades(g, t) || now < m.at) return m.count;
    const u64 n = m.count + ((now - m.at) >> k_scale_of[m.ctrl & 3]);
    if (n < 0x10000) return (u32)n;
    return m.reload + (u32)((n - 0x10000) % (0x10000 - m.reload));
}
static void timer_sync(Gba &g, int t, u64 now) {  // (one whose passing the end nobody notices)
    GbaTimer &m = g.s.timer[t];
    if (!(m.ctrl & 0x80) || cascades(g, t) || now <= m.at) return;
    m.count = gba_timer_count(g, t, now);
    m.at = now - ((now - m.at) & ((1u << k_scale_of[m.ctrl & 3]) - 1));
}
static bool timer_heard(const Gba &g, int t) {  // does something happen when it passes its end?
    const GbaTimer &m = g.s.timer[t];
    if (m.ctrl & 0x40) return true;
    if (t < 3 && (g.s.timer[t + 1].ctrl & 0x84) == 0x84) return true;
    if (t > 1 || !(g.s.io[0x84] & 0x80)) return false;
    const u16 h = ld<u16>(g.s.io + 0x82);
    return ((h & 0x300) && (h >> 10 & 1) == t) || ((h & 0x3000) && (h >> 14 & 1) == t);
}
static u64 timer_end(const Gba &g, int t) {
    const GbaTimer &m = g.s.timer[t];
    if (!(m.ctrl & 0x80) || cascades(g, t) || !timer_heard(g, t)) return ~0ull;
    return m.at + ((u64)(0x10000 - m.count) << k_scale_of[m.ctrl & 3]);
}
static void timer_over(Gba &g, int t, u64 at) {
    GbaTimer &m = g.s.timer[t];
    m.count = m.reload, m.at = at;
    if (m.ctrl & 0x40) gba_irq(g, IRQ_TIMER0 << t);
    if (t < 2) sound_timer(g, t, at);
    if (t < 3 && (g.s.timer[t + 1].ctrl & 0x84) == 0x84 && ++g.s.timer[t + 1].count > 0xffff) timer_over(g, t + 1, at);
}
static void timer_write(Gba &g, u32 reg, u16 v) {
    const int t = (reg - 0x100) / 4;
    GbaTimer &m = g.s.timer[t];
    const u64 now = gba_now(g);
    if (!(reg & 2)) {
        timer_sync(g, t, now);
        m.reload = v;
        return;
    }
    for (int k = 0; k < 4; k++) timer_sync(g, k, now);
    const bool was = m.ctrl & 0x80;
    m.ctrl = v & 0xc7;
    if (!was && (v & 0x80)) m.count = m.reload, m.at = (now + (g.exact ? 2 : 0)) & ~(u64)((1u << k_scale_of[v & 3]) - 1);  // (the divider never stops)
    else m.at = std::max(m.at, now);
    gba_resched(g);
}

// ---------------------------------------------------------------- DMA
static void dma_do(Gba &g, int n) {
    GbaState &s = g.s;
    GbaDma &d = s.dma[n];
    u8 *io = s.io + 0xb0 + 12 * n;
    const u16 ctl = ld<u16>(io + 10);
    const u32 when = ctl >> 12 & 3;
    const bool fifo = when == 3 && (n == 1 || n == 2);
    const bool word = fifo || (ctl & 0x400);
    const u32 size = word ? 4 : 2, count = fifo ? 4 : d.count;
    u32 src = d.src & ~(size - 1), dst = d.dst & ~(size - 1);
    const u32 rs = src >> 24 & 15, rd = dst >> 24 & 15;
    const u32 sm = ctl >> 7 & 3, dm = ctl >> 5 & 3;
    const s32 sstep = rs >= 8 && rs < 14 ? (s32)size : sm == 1 ? -(s32)size : sm == 2 ? 0 : (s32)size;
    const s32 dstep = fifo || dm == 2 ? 0 : dm == 1 ? -(s32)size : (s32)size;
    const s64 budget = s.c.budget;
    // the first of each side at its full cost, the rest in order
    auto each = [&](u32 r, u32 &first, u32 &next) {
        first = word ? g.data32[r] : g.data16[r], next = first;
        if (r >= 8 && r < 14) next = word ? 2 * (g.data32[r] - g.data16[r]) : g.data32[r] - g.data16[r];
    };
    u32 f1, n1, f2, n2;
    each(rs, f1, n1), each(rd, f2, n2);
    const bool eeprom = s.save_kind == SAVE_EEPROM && (rd == 13 || rs == 13);
    if (eeprom && rd == 13) cart_eeprom_write(g, 0, count);
    if (word) {
        for (u32 i = 0; i < count; i++, src += sstep, dst += dstep) {
            if (src >= 0x02000000) s.dma_latch = gba_rd32(g, src);
            gba_wr32(g, dst, s.dma_latch);
        }
    } else {
        for (u32 i = 0; i < count; i++, src += sstep, dst += dstep) {
            if (src >= 0x02000000) s.dma_latch = gba_rd16(g, src) * 0x10001u;
            gba_wr16(g, dst, s.dma_latch & 0xffff);
        }
    }
    s.c.budget = budget - (s64)(g.exact ? x_dma_cost(g, d.src, d.dst, count, word) : 2 + f1 + f2 + (u64)(count - 1) * (n1 + n2));
    d.src = src;
    if (!fifo) d.dst = dst;
    if ((ctl & 0x200) && when) {  // again next time
        const u32 c = ld<u16>(io + 8) & (n == 3 ? 0xffff : 0x3fff);
        d.count = c ? c : n == 3 ? 0x10000 : 0x4000;
        if (dm == 3 && !fifo) d.dst = ld<u32>(io + 4) & (n == 3 ? 0x0fffffff : 0x07ffffff);
    } else {
        d.on = false;
        st<u16>(io + 10, ctl & 0x7fff);
    }
    if (ctl & 0x4000) gba_irq(g, IRQ_DMA0 << n);
}
void gba_dma_now(Gba &g, int n) {
    if (g.s.dma[n].on) dma_do(g, n);
}
static void dma_run(Gba &g, int n) {
    if (!g.exact) return dma_do(g, n);
    g.x.dma_at[n] = (g.x.event ? g.x.event : gba_now(g)) + 2;  // (the processor goes on until then)
    gba_resched(g);
}
void gba_dma_start(Gba &g, u32 when) {
    for (int n = 0; n < 4; n++)
        if (g.s.dma[n].on && (g.s.io[0xb0 + 12 * n + 11] >> 4 & 3) == when) dma_run(g, n);
}
void gba_dma_fifo(Gba &g, int f) {
    for (int n = 1; n < 3; n++)
        if (g.s.dma[n].on && (g.s.io[0xb0 + 12 * n + 11] >> 4 & 3) == 3 && (g.s.dma[n].dst & ~3u) == 0x040000a0u + 4 * f) dma_run(g, n);
}
void gba_dma_video(Gba &g) {
    GbaDma &d = g.s.dma[3];
    if (!d.on || (g.s.io[0xb0 + 36 + 11] >> 4 & 3) != 3) return;
    dma_do(g, 3);
    if (g.s.line == 161) d.on = false, g.s.io[0xb0 + 36 + 11] &= 0x7f;
}
static void dma_write(Gba &g, int n, u16 v) {
    GbaDma &d = g.s.dma[n];
    u8 *io = g.s.io + 0xb0 + 12 * n;
    const bool was = ld<u16>(io + 10) & 0x8000;
    v &= n == 3 ? 0xffe0 : 0xf7e0;
    st<u16>(io + 10, v);
    if (!(v & 0x8000)) {
        d.on = false;
        return;
    }
    if (was) return;
    d.src = ld<u32>(io) & (n ? 0x0fffffff : 0x07ffffff);
    d.dst = ld<u32>(io + 4) & (n == 3 ? 0x0fffffff : 0x07ffffff);
    const u32 c = ld<u16>(io + 8) & (n == 3 ? 0xffff : 0x3fff);
    d.count = c ? c : n == 3 ? 0x10000 : 0x4000;
    d.on = true;
    if (!(v >> 12 & 3)) dma_run(g, n);
    g.s.c.leave = 1;  // (time went by, and something may be due)
}

// ---------------------------------------------------------------- the hardware's registers
static u16 io_read(Gba &g, u32 a) {
    GbaState &s = g.s;
    if (a >= 0x60 && a < 0xa8) return sound_read(g, a);
    switch (a) {
    case 0x04: {
        const u16 v = ld<u16>(s.io + 4) & 0xfff8;
        return v | (s.line >= 160 && s.line < 227 ? 1 : 0) | (s.in_hblank ? 2 : 0) | (s.line == (u32)(v >> 8) ? 4 : 0);
    }
    case 0x06: return (u16)s.line;
    case 0xb8: case 0xc4: case 0xd0: case 0xdc: return 0;
    case 0x100: case 0x104: case 0x108: case 0x10c: return (u16)gba_timer_count(g, (a - 0x100) / 4, gba_now(g));
    case 0x102: case 0x106: case 0x10a: case 0x10e: return s.timer[(a - 0x102) / 4].ctrl;
    case 0x130: return ~s.keys & 0x3ff;
    case 0x128: case 0x134: return serial_read(g, a);
    case 0x140: case 0x150: case 0x152: case 0x154: case 0x156: case 0x158: return joy_read(g, a);
    case 0x200: return s.ie;
    case 0x202: return s.iflag;
    case 0x208: return s.ime;
    case 0x20a: case 0x302: case 0x136: case 0x142: case 0x15a: case 0x206: return 0;
    }
    if ((a >= 0x10 && a < 0x48) || a == 0x4c || a == 0x4e || (a >= 0x54 && a < 0x60) || (a >= 0xa8 && a < 0xb0) || (a >= 0xe0 && a < 0x100) ||
        (a >= 0xb0 && a < 0xe0 && (a - 0xb0) % 12 < 8) || (a >= 0x110 && a < 0x120) || (a >= 0x160 && a < 0x200) || a >= 0x304 || (a > 0x20a && a < 0x300))
        return (u16)(open_bus(g) >> (a & 2 ? 16 : 0));
    return ld<u16>(s.io + a);
}

static void io_write(Gba &g, u32 a, u16 v) {
    GbaState &s = g.s;
    if (a >= 0x60 && a < 0xa8) return sound_write(g, a, v);
    switch (a) {
    case 0x04: st<u16>(s.io + 4, v & 0xff38); return;
    case 0x06: return;
    case 0x28: case 0x2a: case 0x2c: case 0x2e: case 0x38: case 0x3a: case 0x3c: case 0x3e:
        st<u16>(s.io + a, v);
        return ppu_affine_write(g, a);
    case 0xba: case 0xc6: case 0xd2: case 0xde: return dma_write(g, (a - 0xba) / 12, v);
    case 0x100: case 0x102: case 0x104: case 0x106: case 0x108: case 0x10a: case 0x10c: case 0x10e: return timer_write(g, a, v);
    case 0x128: return serial_write(g, v);
    case 0x130: return;
    case 0x134: return serial_lines(g, v);
    case 0x140: case 0x150: case 0x152: case 0x154: case 0x156: case 0x158: return joy_write(g, a, v);
    case 0x132: st<u16>(s.io + a, v), gba_keys(g, s.keys); return;
    case 0x200: s.ie = v & 0x3fff; return gba_check_irq(g);
    case 0x202:
        s.iflag &= ~v;
        if (g.exact) gba_check_irq(g);  // (the line may have gone down)
        return;
    case 0x204: {
        const u16 was = ld<u16>(s.io + a);
        st<u16>(s.io + a, v & 0x7fff);
        if (g.exact) return x_costs(g);
        if ((was ^ v) & 3) gba_costs(g);  // (the save's waits; the cartridge's are one for the whole session, rom_waits)
        return;
    }
    case 0x208: s.ime = v & 1; return gba_check_irq(g);
    case 0x300: return;
    }
    if (a < 0x304) st<u16>(s.io + a, v);
}

// ---------------------------------------------------------------- memory that isn't plain
#define COST16(r) g.s.c.budget -= g.data16[r]
u32 gba_rd16_slow(Gba &g, u32 a) {
    const u32 r = a >> 24;
    if (r < 16) COST16(r);
    switch (r) {
    case 0:
        if (a >= 0x4000) break;
        return g.s.c.r[15] < 0x4000 ? ld<u16>(g.bios + a) : (g.s.bios_latch >> (a & 2 ? 16 : 0)) & 0xffff;
    case 4:
        if (a < 0x04000400) return io_read(g, a & 0x3ff);
        break;
    case 8: case 9: case 10: case 11: case 12: case 13: {
        u16 v;
        if (cart_gpio_read(g, a & 0x1ffffff, &v)) return v;
        if (g.s.save_kind == SAVE_EEPROM && r == 13) return cart_eeprom_read(g);
        if ((a & 0x1ffffff) + 2 <= g.rom_size) return ld<u16>(g.rom + (a & 0x1ffffff));
        return a >> 1 & 0xffff;
    }
    case 14: case 15: return cart_save_read(g, a) * 0x101u;
    }
    return (open_bus(g) >> (a & 2 ? 16 : 0)) & 0xffff;
}
u32 gba_rd8_slow(Gba &g, u32 a) {
    if (a >> 25 == 7) return g.s.c.budget -= g.data16[14], cart_save_read(g, a);
    return gba_rd16_slow(g, a & ~1u) >> (a & 1 ? 8 : 0) & 0xff;
}
u32 gba_rd32_slow(Gba &g, u32 a) {
    const u32 r = a >> 24;
    if (r == 14 || r == 15) return g.s.c.budget -= g.data16[14], cart_save_read(g, a) * 0x01010101u;
    const s64 b = g.s.c.budget;
    const u32 lo = gba_rd16_slow(g, a), v = lo | gba_rd16_slow(g, a + 2) << 16;
    g.s.c.budget = b - (r < 16 ? g.data32[r] : !g.exact);
    return v;
}

// a write to memory translated code came from: the page table has no place for it (rec_gba.cpp took it away)
static u8 *work_ram(Gba &g, u32 a) { return a >> 24 == 2 ? g.s.ewram + (a & 0x3ffff) : a >> 24 == 3 ? g.s.iwram + (a & 0x7fff) : nullptr; }

void gba_wr16_slow(Gba &g, u32 a, u32 v) {
    const u32 r = a >> 24;
    if (r < 16) COST16(r);
    if (u8 *p = work_ram(g, a)) {
        rec_gba_wrote(g, a, 2);
        st<u16>(p, (u16)v);
        return;
    }
    if (r == 4) {
        if (a < 0x04000400) io_write(g, a & 0x3ff, (u16)v);
        return;
    }
    if (r >= 8 && r < 14) {
        if (r == 13 && g.s.save_kind == SAVE_EEPROM) return cart_eeprom_write(g, v & 1, 0);
        return cart_gpio_write(g, a & 0x1ffffff, (u16)v);
    }
    if (r == 14 || r == 15) cart_save_write(g, a, (u8)(v >> (a & 1 ? 8 : 0)));
}
void gba_wr32_slow(Gba &g, u32 a, u32 v) {
    const u32 r = a >> 24;
    if (u8 *p = work_ram(g, a)) {
        g.s.c.budget -= g.data32[r];
        rec_gba_wrote(g, a, 4);
        st<u32>(p, v);
        return;
    }
    if (r == 4 && ((a & 0x3fc) == 0xa0 || (a & 0x3fc) == 0xa4) && a < 0x04000400) {
        g.s.c.budget -= g.data32[4];
        return sound_fifo_push(g, (a >> 2) & 1, v);
    }
    if (r == 14 || r == 15) return g.s.c.budget -= g.data16[14], cart_save_write(g, a, (u8)v);
    const s64 b = g.s.c.budget;
    gba_wr16_slow(g, a, v & 0xffff);
    const s64 between = g.s.c.budget;  // (a write may start a DMA, or move the next event: only the access's own cost is taken once)
    gba_wr16_slow(g, a + 2, v >> 16);
    (void)b, (void)between;
    if (r < 16) g.s.c.budget += 2 * g.data16[r] - g.data32[r];
}
void gba_wr8_slow(Gba &g, u32 a, u32 v) {
    const u32 r = a >> 24;
    v &= 0xff;
    if (r == 14 || r == 15) return g.s.c.budget -= g.data16[14], cart_save_write(g, a, (u8)v);
    if (r < 16) COST16(r);
    if (u8 *p = work_ram(g, a)) {
        rec_gba_wrote(g, a, 1);
        *p = (u8)v;
        return;
    }
    switch (r) {
    case 4: {
        if (a >= 0x04000400) return;
        const u32 reg = a & 0x3ff;
        if (reg == 0x301) {  // sleep until an interrupt
            g.s.c.halted = 1, g.s.c.leave = 1;
            return;
        }
        u16 w;
        if (reg == 0x202 || reg == 0x203) w = 0;  // (written ones are cleared: only this byte's)
        else if (reg >= 0x100 && reg < 0x110) w = reg & 2 ? g.s.timer[(reg - 0x100) / 4].ctrl : g.s.timer[(reg - 0x100) / 4].reload;
        else if (reg >= 0x200 && reg < 0x20c) w = reg < 0x202 ? g.s.ie : reg >= 0x208 && reg < 0x20a ? g.s.ime : ld<u16>(g.s.io + (reg & ~1u));
        else w = ld<u16>(g.s.io + (reg & ~1u));
        if (reg >= 0x60 && reg < 0xa0) return sound_write(g, 0x10000 | reg, (u16)v);  // (a register of eight bits: only it)
        io_write(g, reg & ~1u, (u16)(reg & 1 ? (w & 0xff) | v << 8 : (w & 0xff00) | v));
        return;
    }
    case 5: st<u16>(g.s.pal + (a & 0x3fe), (u16)(v * 0x101)); return;
    case 6: {
        u32 o = a & 0x1fffe;
        if (o >= 0x18000) o -= 0x8000;
        if (o < ((g.s.io[0] & 7) >= 3 ? 0x14000u : 0x10000u)) st<u16>(g.s.vram + o, (u16)(v * 0x101));
        return;
    }
    case 8: case 9: case 10: case 11: case 12: case 13: return cart_gpio_write(g, a & 0x1fffffe, (u16)v);
    }
}

// ---------------------------------------------------------------- the next event
void gba_resched(Gba &g) {
    GbaState &s = g.s;
    u64 at = s.line_at + (s.in_hblank ? 1232 : 1006);
    for (int t = 0; t < 4; t++) at = std::min(at, timer_end(g, t));
    if (s.serial_at) at = std::min(at, s.serial_at);
    at = std::min(at, g.stop);
    if (g.exact)
        for (const u64 t : g.x.dma_at) at = std::min(at, t);
    if ((s64)at == s.c.deadline) return;
    if ((s64)at < s.c.deadline) s.c.leave = 1;
    s.c.budget += (s64)at - s.c.deadline;
    s.c.deadline = (s64)at;
}

static bool line_event(Gba &g) {
    GbaState &s = g.s;
    const u16 stat = ld<u16>(s.io + 4);
    if (!s.in_hblank) {
        s.in_hblank = true;
        if (s.line < 160) ppu_line(g, s.line), gba_dma_start(g, 2);
        if (s.line >= 2 && s.line < 162) gba_dma_video(g);
        if (stat & 0x10) gba_irq(g, IRQ_HBLANK);
        return false;
    }
    s.in_hblank = false;
    s.line_at += 1232;
    if (++s.line == 228) {
        s.line = 0;
        for (int i = 0; i < 2; i++) ppu_affine_write(g, 0x28 + 16 * i), ppu_affine_write(g, 0x2c + 16 * i);
    }
    if ((stat & 0x20) && s.line == (u32)(stat >> 8)) gba_irq(g, IRQ_VCOUNT);
    if (s.line != 160) return false;
    if (stat & 8) gba_irq(g, IRQ_VBLANK);
    gba_dma_start(g, 1);
    s.frames++;
    return true;
}

bool gba_events(Gba &g) {
    GbaState &s = g.s;
    bool frame = false;
    while (s.c.budget <= 0 && !frame) {
        const u64 now = gba_now(g);
        const u64 line = s.line_at + (s.in_hblank ? 1232 : 1006);
        u64 at = line;
        int what = 4;
        for (int t = 0; t < 4; t++) {
            const u64 e = timer_end(g, t);
            if (e < at) at = e, what = t;
        }
        if (s.serial_at && s.serial_at < at) at = s.serial_at, what = 5;
        if (g.exact)
            for (int n = 0; n < 4; n++)
                if (g.x.dma_at[n] < at) at = g.x.dma_at[n], what = 6 + n;
        if (g.stop < at) at = g.stop, what = 10;
        if (at > now) {
            gba_resched(g);
            continue;
        }
        if (what == 10) {  // (its turn is over)
            g.stopped = true;
            break;
        }
        g.x.event = at;
        if (what >= 6) {
            g.x.event = 0, g.x.dma_at[what - 6] = ~0ull;
            gba_dma_now(g, what - 6);
        } else if (what < 4) {
            timer_over(g, what, at);
        } else if (what == 4) {
            frame = line_event(g);
        } else {
            serial_over(g);
        }
        g.x.event = 0;
        gba_resched(g);
    }
    return frame;
}

}  // namespace gbx
