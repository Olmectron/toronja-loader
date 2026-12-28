// A DSi's memory and registers: how its own menu leaves them for a game of its shop, the new shared memory, the new DMA, the AES engine,
// the chips behind I2C, and the BIOS calls a DS doesn't have. Written from the public documentation of the hardware (GBATEK).
#include "dsi.h"

#include <stdio.h>
#include <stdlib.h>

#include <algorithm>

namespace ds {

static u32 le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }
static void put16(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8); }
static void put32(u8 *p, u32 v) { put16(p, v), put16(p + 2, v >> 16); }

// ---------------------------------------------------------------- the card image
// One for a DSi alone (its unit code is 3), as its shop's games are. (Those for both consoles play as a DS's.)
bool dsi_load(Ds &d, std::string *err) {
    d.dsi.reset();
    u8 h[0x1000];
    d.rom.read(0, h, sizeof h);
    if (h[0x12] != 3) return true;
    if (d.rom.size() < 0x4000) {
        *err = "too small for a DSi game's image";
        return false;
    }
    // some tools that work on DS images wipe what a DSi's header has beyond a DS's: where its programs are, and how to read them
    if (std::all_of(h + 0x1c0, h + 0x240, [](u8 b) { return !b; })) {
        *err = "this copy of a DSi game has its DSi header blank: the tool it went through erased it, and the game can't start without it. "
               "Make the copy again from the original";
        return false;
    }
    for (u32 o : {0x20u, 0x30u, 0x1c0u, 0x1d0u})
        if ((u64)le32(h + o) + le32(h + o + 12) > d.rom.size()) {
            *err = "this copy of a DSi game is cut short";
            return false;
        }
    d.dsi = std::make_shared<Dsi>();
    memcpy(d.dsi->header, h, sizeof h);
    return true;
}

// ---------------------------------------------------------------- the start
void dsi_reset(Ds &d) {
    std::shared_ptr<Dsi> old = d.dsi;
    d.dsi = std::make_shared<Dsi>();
    Dsi &s = *d.dsi;
    memcpy(s.header, old->header, sizeof s.header);
    const u8 *h = s.header;
    s.wram_kept.assign(3 * 0x40000, 0), s.wram = s.wram_kept.data();
    memcpy(s.slot, h + 0x180, 20);
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < 3; i++) s.window[c][i] = le32(h + 0x194 + c * 12 + i * 4);
    s.protect = le32(h + 0x1ac) & 0xffffff;
    s.clk[0] = 0x0087, s.clk[1] = 0x0187;  // (the ARM9 at 134 MHz)
    s.ext[0] = 0x8307f100;
    s.ext[1] = 0x93fffb06 | (le32(h + 0x1b8) & 0x80040407);
    s.tsc_old = !(h[0x1bf] & 1);
    for (u32 i = 0; i < 256; i++) s.bptwl[i] = 0x5a;
    static const u8 k_chip[][2] = {{0x00, 0x33}, {0x01, 0}, {0x02, 0x50}, {0x10, 0}, {0x11, 0}, {0x12, 0}, {0x20, 0x8f}, {0x21, 7}, {0x22, 0}, {0x30, 0x12},
                                   {0x31, 0}, {0x40, 0x1f}, {0x41, 4}, {0x50, 0}, {0x60, 0}, {0x61, 1}, {0x62, 0}, {0x63, 0}, {0x70, 1}, {0x71, 0},
                                   {0x72, 0}, {0x73, 0}, {0x74, 0}, {0x75, 0}, {0x76, 0}, {0x77, 0}, {0x80, 0x10}, {0x81, 0x64}};
    for (const auto &r : k_chip) s.bptwl[r[0]] = r[1];
    static const u8 k_gpio[6] = {0x80, 0x80, 0, 0, 0, 0};
    memcpy(s.gpio, k_gpio, 6);
    d.dsi_next = ~0ull;
}

// a program of the image, its part under the header's key read
static void load_program(Ds &d, Cpu &c, u32 rom, u32 to, u32 size) {
    if (!size) return;
    const u8 *h = d.dsi->header;
    std::vector<u8> b((size + 15) & ~15u);
    d.rom.read(rom, b.data(), b.size());
    u8 key[16];
    if ((h[0x1c] & 4) || (h[0x1bf] & 0x80)) memcpy(key, h, 16);
    else {
        u8 x[16] = {'N', 'i', 'n', 't', 'e', 'n', 'd', 'o'};
        for (int i = 0; i < 4; i++) x[8 + i] = h[0x0c + i], x[12 + i] = h[0x0f - i];
        dsi_scramble(x, h + 0x350, key);
    }
    for (int area = 0; area < 2 && (h[0x1c] & 2); area++) {
        const u32 at = le32(h + 0x220 + area * 8), n = le32(h + 0x224 + area * 8);
        if (!n || at < rom || at >= rom + size) continue;
        aes_ctr_dsi(key, h + (area ? 0x314 : 0x300), b.data() + (at - rom), std::min<size_t>(n, b.size() - (at - rom)));
    }
    for (u32 i = 0; i < size; i++) wr8(c, to + i, b[i]);
}

static u8 bcd(int v) { return (u8)((v / 10) << 4 | (v % 10)); }

static void clock_set(Ds &d) {  // the ARM9's: 67 or 134 MHz
    if (d.c9.fast == (d.dsi->clk[0] & 1)) return;
    d.c9.fast = d.dsi->clk[0] & 1;
    map_memory(d);  // (what was translated counts its time)
}

void dsi_boot(Ds &d) {
    Dsi &s = *d.dsi;
    const u8 *h = s.header;
    u8 *ram = d.main_ram;
    memset(ram + 0x7ff000, 0, 0x1000);  // (what a DS's game finds there)
    load_program(d, d.c9, le32(h + 0x1c0), le32(h + 0x1c8), le32(h + 0x1cc));
    load_program(d, d.c7, le32(h + 0x1d0), le32(h + 0x1d8), le32(h + 0x1dc));
    disk_make(d);
    clock_set(d);

    // the console's own: its region, one the game was sold in, and a language of that region
    static const struct { u8 region, languages; } k_places[] = {{1, 0x26}, {2, 0x3e}, {3, 0x02}, {0, 0x01}, {4, 0x40}, {5, 0x80}};
    const u32 sold = le32(h + 0x1b0);
    int place = -1, language = d.language;
    for (int pass = 0; pass < 2 && place < 0; pass++)
        for (int i = 0; i < 6 && place < 0; i++)
            if ((sold >> k_places[i].region & 1) && (pass || (k_places[i].languages >> d.language & 1))) place = i;
    if (place < 0) place = 0;
    if (!(k_places[place].languages >> language & 1)) language = __builtin_ctz(k_places[place].languages & ~1u ? k_places[place].languages & ~1u : 1);

    // the user's settings, as the internal memory's file has them (from its 0x88 on)
    const u8 *old = &d.firmware[0x3ff00];
    u8 *cfg = ram + 0x400;
    memset(cfg, 0, 0x128);
    put32(cfg, 0x0100000f);
    cfg[5] = place == 0 ? 49 : place == 3 ? 1 : 110, cfg[6] = (u8)language;
    cfg[0x10] = 1;  // (the agreement for the network, accepted)
    memcpy(cfg + 0x30, old + 0x58, 12);
    static const u8 k_after[4] = {0x9c, 0x20, 0x01, 0x02};
    memcpy(cfg + 0x3c, k_after, 4);
    cfg[0x44] = old[2], cfg[0x46] = old[3], cfg[0x47] = old[4];
    memcpy(cfg + 0x48, old + 6, 20);

    // two copies of the header, whole, and a DS's short ones
    memcpy(ram + 0xffe000, h, 0x1000);
    memcpy(ram + 0xffc000, h, 0x1000);
    memcpy(ram + 0xfffe00, h, 0x160);
    memcpy(ram + 0xfffa80, h, 0x160);
    // the internal memory's chip as the menu left it, ready to be read
    u8 *m = ram + 0xffd7bc;
    memset(m, 0, 0x44);
    memcpy(m, k_disk_id[0], 16), memcpy(m + 0x10, k_disk_id[1], 16);
    put32(m + 0x20, 0x80ff8080);
    put16(m + 0x2c, 1), put16(m + 0x2e, 1);              // (its address on the bus, and that it isn't a card)
    put32(m + 0x38, 0x900);                              // (its state: ready; the last error, before it: none)
    put16(m + 0x3c, 0x0100), put16(m + 0x3e, 0x40e0);    // the clock and the bus's options
    put16(m + 0x42, 1);                                  // the controller's port
    // the games in it: this one
    u8 *t = ram + 0xffd800;
    memset(t, 0, 0x800);
    t[0] = 1;
    for (int o : {0x10, 0x20, 0x30, 0x40}) t[o] = 1;
    memcpy(t + 0x50, h + 0x230, 8);

    u8 *b = ram + 0xfffc00;
    memset(b, 0, 0x100);
    static const u8 k_c24[5] = {4, 0, 0x73, 1, 3};
    memcpy(b + 0x24, k_c24, 5);
    b[0x40] = 3;  // started from the internal memory
    memcpy(b + 0x80, old, 0x70);
    b[0x80 + 0x64] = (u8)((b[0x80 + 0x64] & ~7) | (language < 6 ? language : 1));
    memcpy(b + 0xf4, d.mac, 6);
    put16(b + 0xfa, 0x1041);
    u8 *w = ram + 0xfffd00;
    memset(w, 0, 0x100);
    put32(w + 0x68, k_places[place].languages);
    w[0x70] = k_places[place].region;
    memcpy(w + 0x71, "TW000000000", 11);
    w[0xe8] = bcd(10), w[0xe9] = bcd(1), w[0xea] = bcd(1);
    put32(w + 0xf0, s.ext[1]);
    w[0xfa] = 0x80, w[0xfb] = 1;
    put32(w + 0xfc, 0x02000400);
    for (u32 a : {0x380ffc4u}) wr32(d.c7, a, s.ext[1]);
    if (const u32 at = le32(h + 0x1d4)) {
        u8 list[0x400];
        disk_devices(d, list);
        for (u32 i = 0; i < sizeof list; i++) wr8(d.c7, at + i, list[i]);
    }
    d.c7.ie = IE2_BIT, d.c7.iflags = 0;
    d.exmemcnt = 0xe000;
}

// ---------------------------------------------------------------- the ARM7's second interrupts
static void look_irq2(Ds &d) {
    Dsi &s = *d.dsi;
    const bool on = s.ie2 & s.if2;
    d.c7.ie |= IE2_BIT;
    if (!on) d.c7.iflags &= ~IE2_BIT;
    else if (!(d.c7.iflags & IE2_BIT)) raise_irq(d.c7, 26);
}
void dsi_irq_written(Ds &d) { look_irq2(d); }
void raise_irq2(Ds &d, int bit) {
    d.dsi->if2 |= 1u << bit;
    d.c7.idle = false;
    look_irq2(d);
}

void dsi_soon(Ds &d, u64 at) { d.dsi_next = std::min(d.dsi_next, at); }

// ---------------------------------------------------------------- the new shared memory
// Each piece belongs to a processor (or to the DSP) at a place of its own image; each processor sees each image through a window
void dsi_map(Ds &d, Cpu &c) {
    Dsi &s = *d.dsi;
    const int cpu = c.arm9 ? 0 : 1;
    for (u32 a = 0x0c000000; a < 0x0d000000; a += 0x1000) c.pt[a >> 12] = d.main_ram + (a & d.ram_mask);
    for (int bank = 2; bank >= 0; bank--) {  // (A over B over C)
        const u32 w = s.window[cpu][bank], unit = bank ? 0x8000 : 0x10000;
        const u32 from = 0x03000000 + (bank ? (w >> 3 & 0x1ff) * unit : (w >> 4 & 0xff) * unit);
        const u32 to = 0x03000000 + (bank ? (w >> 19 & 0x3ff) * unit : (w >> 20 & 0x1ff) * unit);
        const u32 code = w >> 12 & 3, size = bank ? 0x8000u << code : code < 2 ? 0x10000u : 0x8000u << code;
        for (u32 a = from; a < to && a < 0x04000000; a += 0x1000) {
            const u32 piece = (a & (size - 1)) / unit;
            u8 *p = nullptr;
            const int first = bank == 0 ? 0 : bank == 1 ? 4 : 12, n = bank ? 8 : 4;
            for (int i = 0; i < n && !p; i++) {
                const u8 v = s.slot[first + i];
                if (!(v & 0x80) || (bank ? (v & 3) != cpu : (v & 1) != cpu) || (v >> 2 & (bank ? 7u : 3u)) != piece) continue;
                p = s.wram + bank * 0x40000 + i * unit + (a & (unit - 1));
            }
            c.pt[a >> 12] = p;
        }
    }
}

// ---------------------------------------------------------------- the new DMA
static void ndma_run(Cpu &c, int ch, u32 n) {
    Ds &d = *c.ds;
    Ndma &m = d.dsi->dma[c.arm9 ? 0 : 1][ch];
    static const int k_step[4] = {4, -4, 0, 0};
    const int ss = k_step[m.cnt >> 13 & 3], ds = k_step[m.cnt >> 10 & 3];
    const bool fill = (m.cnt >> 13 & 3) == 3;
    u32 s = m.cur_src, t = m.cur_dst;
    if (c.arm9 && ds > 0 && (t >> 24 == 5 || t >> 24 == 6) && (m.cnt >> 24 & 31) == 7) gpu2d_sent(d, t, n * 4);
    const bool tcm = c.arm9 && (d.c9.cp15_ctrl & (1u << 16));
    for (u32 i = 0; i < n; i++, s += ss, t += ds) {
        u32 a = s, b = t;
        if (tcm && a - c.dtcm_base < c.dtcm_size) dsi_dma_place(a);
        if (tcm && b - c.dtcm_base < c.dtcm_size) dsi_dma_place(b);
        const u32 v = fill ? m.fill : a < 0x02000000 ? 0 : rd32(c, a);
        if (b >= 0x02000000) wr32(c, b, v);
    }
    m.cur_src = s, m.cur_dst = t;
    c.budget -= n / 2;
}
// (main memory is there again, away from the DTCM)
bool dsi_dma_place(u32 &a) {
    if (a >> 24 == 2) return a += 0x0a000000, true;
    return false;
}
static bool ndma_block(Cpu &c, int ch) {
    Ds &d = *c.ds;
    Ndma &m = d.dsi->dma[c.arm9 ? 0 : 1][ch];
    if (m.busy) return false;
    m.busy = true;
    const u32 mode = m.cnt >> 24 & 31, block = m.block & 0xffffff ? m.block & 0xffffff : 0x1000000;
    const bool forever = m.cnt >> 29 & 1;
    bool done = false;
    if (mode >= 0x10) {
        ndma_run(c, ch, block);
        done = true;
    } else {
        const u32 n = forever ? block : std::min(block, m.left);
        ndma_run(c, ch, n);
        if (!forever) m.left -= n, done = !m.left;
        if (m.cnt & 0x1000) m.cur_dst = m.dst & ~3u;
        if (m.cnt & 0x8000) m.cur_src = m.src & ~3u;
    }
    m.busy = false;
    if (done) m.cnt &= ~0x80000000u;
    if ((done || forever) && (m.cnt & 0x40000000)) raise_irq(c, 28 + ch);
    return true;
}
bool ndma_start(Cpu &c, int mode) {
    bool any = false;
    for (int ch = 0; ch < 4; ch++) {
        const Ndma &m = c.ds->dsi->dma[c.arm9 ? 0 : 1][ch];
        if ((m.cnt >> 31) && (int)(m.cnt >> 24 & 31) == mode) any |= ndma_block(c, ch);
    }
    return any;
}
static void aes_go(Ds &d);
static void ndma_control(Cpu &c, int ch, u32 v) {
    Ds &d = *c.ds;
    Ndma &m = d.dsi->dma[c.arm9 ? 0 : 1][ch];
    const bool was = m.cnt >> 31;
    m.cnt = v;
    if (was || !(v >> 31)) return;
    m.cur_src = m.src & ~3u, m.cur_dst = m.dst & ~3u;
    m.left = m.total & 0xfffffff ? m.total & 0xfffffff : 0x10000000;
    const u32 mode = v >> 24 & 31;
    if (mode >= 0x10) ndma_block(c, ch);
    else if (c.arm9 && mode == 0x0a) dsi_geometry(d);
    else if (!c.arm9 && mode == 8) sd_ready(d);
    else if (!c.arm9 && (mode == 0x0a || mode == 0x0b)) aes_go(d);
    else if (!(mode == 6 || mode == 7 || mode == 0x0c || mode == 4 || mode == 8 || mode == 9)) {
        static int told;
        if (told++ < 8) log("[dsi] ARM%d: a DMA that waits for %x isn't done\n", c.arm9 ? 9 : 7, mode);
    }
}
// the geometry's FIFO, less than half full: it takes everything at once
void dsi_geometry(Ds &d) {
    while (gpu3d_fifo_takes() && ndma_start(d.c9, 0x0a)) {}
}

// ---------------------------------------------------------------- AES
// The engine's blocks are the other way round from AES's usual order: its first byte is their last
static void aes_key(Dsi &s) {
    Aes &a = s.aes;
    const int n = a.cnt >> 26 & 3;
    a.plain = n == 3;
    u8 k[16];
    for (int i = 0; i < 16; i++) k[i] = a.key[n][15 - i];
    aes_expand(k, a.round);
}
static void aes_stream(Aes &a, u8 out[16]) {  // the counter's next block
    u8 b[16];
    for (int i = 0; i < 16; i++) b[i] = a.ctr[15 - i];
    aes_block(a.round, b);
    for (int i = 0; i < 16; i++) out[i] = b[15 - i];
    for (int i = 0; i < 16 && !++a.ctr[i]; i++) {}
}
static void aes_sum(Aes &a, const u8 b[16]) {
    u8 t[16];
    for (int i = 0; i < 16; i++) t[i] = a.cbc[15 - i] ^ b[15 - i];
    aes_block(a.round, t);
    for (int i = 0; i < 16; i++) a.cbc[i] = t[15 - i];
}
static void aes_start(Ds &d) {
    Aes &a = d.dsi->aes;
    const int mode = a.cnt >> 28 & 3;
    a.moving = true;
    a.macs = mode < 2;
    a.extra = a.macs ? a.blocks & 0xffff : 0, a.data = a.blocks >> 16;
    if (!a.macs) memcpy(a.ctr, a.iv, 16);
    else {
        const u32 len = a.data * 16, n = std::max(1u, a.cnt >> 16 & 7);
        a.ctr[0] = a.ctr[1] = a.ctr[2] = 0;
        memcpy(a.ctr + 3, a.iv, 12), a.ctr[15] = 2;
        u8 b[16];
        b[0] = (u8)len, b[1] = (u8)(len >> 8), b[2] = (u8)(len >> 16);
        memcpy(b + 3, a.iv, 12), b[15] = (u8)((a.extra ? 0x40 : 0) | n << 3 | 2);
        memset(a.cbc, 0, 16);
        aes_sum(a, b);
        ++a.ctr[0];
    }
    a.cnt &= ~(1u << 21);
}
static void aes_take(Aes &a, u8 b[16]) {
    memcpy(b, a.in, 16);
    a.nin -= 4;
    memmove(a.in, a.in + 4, (size_t)a.nin * 4);
}
static void aes_end(Ds &d) {
    Aes &a = d.dsi->aes;
    a.moving = false;
    a.cnt &= ~0x80000000u;
    if (a.cnt & 0x40000000) raise_irq2(d, 12);
}
static bool aes_step(Ds &d) {  // a block, if there is one and room for it. False: it waits
    Aes &a = d.dsi->aes;
    if (!a.moving) return false;
    const int mode = a.cnt >> 28 & 3;
    u8 b[16], k[16];
    if (a.extra) {
        if (a.nin < 4 || ((a.cnt >> 19 & 1) && a.nout > 12)) return false;
        aes_take(a, b);
        aes_sum(a, b);
        if (a.cnt >> 19 & 1) memcpy(a.out + a.nout, b, 16), a.nout += 4;
        a.extra--;
        if (a.extra || a.data || a.macs) return true;
    } else if (a.data) {
        if (a.nin < 4 || a.nout > 12) return false;
        aes_take(a, b);
        if (mode == 1) aes_sum(a, b);
        if (!a.plain) {
            aes_stream(a, k);
            for (int i = 0; i < 16; i++) b[i] ^= k[i];
        }
        if (mode == 0) aes_sum(a, b);
        memcpy(a.out + a.nout, b, 16), a.nout += 4;
        if (--a.data || a.macs) return true;
    } else if (a.macs) {
        const bool given = mode == 0 && !(a.cnt >> 20 & 1);
        if ((given && a.nin < 4) || (mode == 1 && a.nout > 12)) return false;
        a.ctr[0] = a.ctr[1] = a.ctr[2] = 0;
        aes_stream(a, k);
        for (int i = 0; i < 16; i++) k[i] ^= a.cbc[i];
        if (mode == 1) memcpy(a.out + a.nout, k, 16), a.nout += 4;
        else {
            if (given) aes_take(a, b);
            else memcpy(b, a.mac, 16);
            const u32 size = std::max(4u, (a.cnt >> 16 & 7) * 2 + 2);
            if (!memcmp(b + 16 - size, k + 16 - size, size)) a.cnt |= 1u << 21;
        }
    }
    aes_end(d);
    return true;
}
static void aes_go(Ds &d) {  // the engine and the DMAs that feed and empty it, as far as they get
    Aes &a = d.dsi->aes;
    static const int k_out[4] = {4, 8, 12, 16};
    for (bool on = true; on;) {
        on = false;
        while (aes_step(d)) on = true;
        if (a.nout >= std::min(k_out[a.cnt >> 14 & 3], a.moving ? 16 : std::max(a.nout, 1))) on |= ndma_start(d.c7, 0x0b);
        if (a.moving && a.nin <= (int)(a.cnt >> 12 & 3) * 4) on |= ndma_start(d.c7, 0x0a);
    }
}
static u32 aes_out(Ds &d) {
    Aes &a = d.dsi->aes;
    if (!a.nout) return 0;
    const u32 v = a.out[0];
    memmove(a.out, a.out + 1, (size_t)--a.nout * 4);
    while (aes_step(d)) {}
    return v;
}
static void aes_in(Ds &d, u32 v) {
    Aes &a = d.dsi->aes;
    if (a.nin == 16) aes_go(d);
    if (a.nin == 16) {
        static int told;
        if (told++ < 4) log("[dsi] the AES engine's FIFO is full: a word lost\n");
        return;
    }
    a.in[a.nin++] = v;
    if (a.nin >= 4) aes_go(d);
}
static u32 aes_read(Ds &d, u32 o) {  // (a word)
    Aes &a = d.dsi->aes;
    if (o == 0) return (a.cnt & ~0x3ffu) | (u32)a.nin | (u32)a.nout << 5;
    if (o == 4) return a.blocks;
    if (o == 0xc) return aes_out(d);
    return 0;
}
static void aes_write(Ds &d, u32 o, u32 v, u32 mask) {
    Aes &a = d.dsi->aes;
    auto into = [&](u8 *p) { put32(p, (le32(p) & ~mask) | (v & mask)); };
    if (o == 0) {
        const u32 was = a.cnt;
        v = (was & ~mask) | (v & mask);
        a.cnt = (v & 0xff9ff000) | (was & (1u << 21));
        if (v & mask & 0x400) a.nin = 0;
        if (v & mask & 0x800) a.nout = 0;
        if (v & mask & (1u << 24)) aes_key(*d.dsi);
        a.cnt &= ~(1u << 24);
        if ((v >> 31) && !(was >> 31)) aes_start(d);
        if (!(v >> 31)) a.moving = false;
        aes_go(d);
    } else if (o == 4) a.blocks = (a.blocks & ~mask) | (v & mask);
    else if (o == 8) aes_in(d, v);
    else if (o >= 0x20 && o < 0x30) into(a.iv + (o - 0x20));
    else if (o >= 0x30 && o < 0x40) into(a.mac + (o - 0x30));
    else if (o >= 0x40 && o < 0x100) {
        const u32 n = (o - 0x40) / 0x30, at = (o - 0x40) % 0x30;
        into(a.key[n] + at);
        if (at == 0x2c && (mask >> 24)) dsi_scramble(a.key[n] + 0x10, a.key[n] + 0x20, a.key[n]);
    }
}

// ---------------------------------------------------------------- I2C: the console's chip (battery, volume, buttons), and the cameras' places, empty
static void leave(Ds &d) {  // the console starts again, with the title the game left written: itself, or none for the menu
    const u8 *w = d.main_ram + 0x300;
    d.dsi->again = !memcmp(w, "TLNC", 4) && !memcmp(w + 0x10, d.dsi->header + 0x230, 8);
    d.closed = !d.dsi->again;
    log(d.closed ? "[dsi] the game went back to the console's menu\n" : "[dsi] the game starts again\n");
}

void dsi_again(Ds &d) {
    save_flush(d);
    const std::vector<u8> save = d.save, priv = d.dsi->priv;
    memset(d.main_ram + 0x300, 0, d.ram_mask + 1 - 0x300);  // (before it: what it left for itself)
    memset(d.swram, 0, 0x8000), memset(d.wram7, 0, 0x10000), memset(d.palette, 0, 0x800), memset(d.oam, 0, 0x800), memset(d.vram, 0, 0xa4000);
    reset(d);
    d.save = save, d.dsi->priv = priv;  // (a card that couldn't be written)
}

static void i2c_go(Ds &d, u8 v) {
    Dsi &s = *d.dsi;
    s.i2c_cnt = v & 0x7f;
    if (!(v & 0x80)) return;
    bool ok = true;
    if (v & 2) {  // start: the device, and whether it is read
        s.i2c_dev = s.i2c_data, s.i2c_step = (s.i2c_data & 1) ? 2 : 1;
        ok = (s.i2c_data & 0xfe) == 0x4a;
    } else if ((s.i2c_dev & 0xfe) != 0x4a) ok = false;
    else if (v & 0x20) s.i2c_data = s.bptwl[s.i2c_at++];
    else if (s.i2c_step == 1) s.i2c_at = s.i2c_data, s.i2c_step = 2;
    else {
        const u8 at = s.i2c_at++;
        if (at == 0x11 && s.i2c_data) leave(d);
        else if (at >= 0x30 || at == 0x12) s.bptwl[at] = s.i2c_data;
    }
    if (v & 1) s.i2c_step = 0;
    if (!(v & 0x20)) s.i2c_cnt = (u8)((s.i2c_cnt & ~0x10) | (ok ? 0x10 : 0));
    if (v & 0x40) raise_irq2(d, 13);
}

// ---------------------------------------------------------------- the touch screen's chip, its registers in pages
u8 dsi_tsc(Ds &d, u8 v, u16 x, u16 y) {
    Dsi &s = *d.dsi;
    const bool hold = d.spicnt & 0x800;
    u8 out = 0;
    if (!s.tsc_step) {
        s.tsc_at = v >> 1, s.tsc_reads = v & 1, s.tsc_step = 1;
        s.tsc[3][9] = d.touching ? 0x80 : 0x40;
        s.tsc[3][0x0e] = (u8)((s.tsc[3][0x0e] & ~3) | (d.touching ? 0 : 3));
        for (int i = 0; i < 10; i++) {
            const u16 at = i < 5 ? x : y, w = d.touching ? at & 0xfff : 0xf000;
            s.tsc[0xfc][1 + 2 * i] = (u8)(w >> 8), s.tsc[0xfc][2 + 2 * i] = (u8)w;
        }
    } else {
        const u8 at = s.tsc_at++ & 0x7f;
        if (s.tsc_reads) out = at ? s.tsc[s.tsc_page][at] : s.tsc_page;
        else if (!at) s.tsc_page = v;
        else {
            s.tsc[s.tsc_page][at] = v;
            if (s.tsc_page == 0xff && at == 5) s.tsc_old = true;  // (from here on as a DS's)
        }
    }
    if (!hold) s.tsc_step = 0;
    return out;
}

// ---------------------------------------------------------------- the microphone: silence, at its pace
static void mic_run(Ds &d) {
    Dsi &s = *d.dsi;
    if (!(s.mic & 0x8000)) return (void)(s.mic_at = ~0ull);
    s.mic_have = std::min(s.mic_have + 8, 16u);
    if (s.mic_have >= 8 && (s.mic & 0x2000)) raise_irq2(d, 14);
    while (s.mic_have >= 8 && ndma_start(d.c7, 0x0c)) {}
    const u32 per = (s.sndex & 0x2000 ? 704 : 1024) * ((s.mic >> 2 & 3) + 1);  // cycles a sample
    s.mic_at = d.sys_cycles + per * ((s.mic & 3) ? 16 : 8);
}

void dsi_run(Ds &d) {
    Dsi &s = *d.dsi;
    d.dsi_next = ~0ull;
    sd_run(d);
    if (d.sys_cycles >= s.mic_at) mic_run(d);
    for (const Sd &c : s.sd) dsi_soon(d, std::min(c.cmd_at, c.block_at));
    dsi_soon(d, s.mic_at);
}

// ---------------------------------------------------------------- the registers
static void told(Cpu &c, const char *what, u32 a, u32 v) {
    static std::vector<u32> seen;  // each once
    const u32 key = (a & 0xffff) | (c.arm9 ? 0x80000000u : 0) | (what[0] == 'w' ? 0x40000000u : 0);
    if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
    seen.push_back(key);
    log("[dsi] ARM%d %s %08x (%04x) at pc %08x\n", c.arm9 ? 9 : 7, what, a, v, c.last_pc);
}

u16 dsi_read16(Cpu &c, u32 a) {
    Ds &d = *c.ds;
    Dsi &s = *d.dsi;
    const int cpu = c.arm9 ? 0 : 1;
    const u32 o = a & 0xfffe;
    auto half = [&](u32 w) { return (u16)(w >> ((o & 2) * 8)); };
    auto at = [&](const u8 *p) { return (u16)(p[0] | p[1] << 8); };
    if (o == 0x218 || o == 0x21a) return cpu ? half(s.ie2) : 0;
    if (o == 0x21c || o == 0x21e) return cpu ? half(s.if2) : 0;
    if (o < 0x4000) return 0;
    if (o < 0x4040) switch (o & 0x3e) {
        case 0x00: return cpu ? s.rom : s.rom & 3;
        case 0x04: return s.clk[cpu];
        case 0x06: return s.rst[cpu];
        case 0x08: case 0x0a: return half(s.ext[cpu]);
        case 0x10: return s.mc;
        case 0x12: case 0x14: return cpu ? s.mc_delay[(o & 0x3e) == 0x14] : 0;
        case 0x20: return cpu ? s.wl : 0;
        default: return 0;
        }
    if (o < 0x4054) return at(s.slot + (o - 0x4040));
    if (o < 0x4060) return half(s.window[cpu][(o - 0x4054) / 4]);
    if (o < 0x4064) return half(s.protect);
    if (o >= 0x4100 && o < 0x4174) {
        if (o < 0x4104) return half(s.dma_all[cpu]);
        const Ndma &m = s.dma[cpu][(o - 0x4104) / 0x1c];
        const u32 *w[7] = {&m.src, &m.dst, &m.total, &m.block, &m.timing, &m.fill, &m.cnt};
        return half(*w[(o - 0x4104) % 0x1c / 4]);
    }
    if (cpu) {
        if (o >= 0x4400 && o < 0x4500) return o == 0x440c || o == 0x440e ? 0 : half(aes_read(d, o & 0xfc));
        if (o == 0x4500) return (u16)(s.i2c_data | s.i2c_cnt << 8);
        if (o == 0x4600) return (u16)((s.mic & 0xe00f) | (s.mic_have < 8 ? 0x100 : 0) | (s.mic_have >= 8 ? 0x200 : 0) | (s.mic_have >= 16 ? 0x400 : 0));
        if (o == 0x4604 || o == 0x4606) return 0;
        if (o == 0x4700) return s.sndex;
        if (o >= 0x4800 && o < 0x4c00) return sd_read16(d, o >= 0x4a00, o & 0x1ff);
        if (o >= 0x4c00 && o < 0x4c06) return at(s.gpio + (o - 0x4c00));
        if (o >= 0x4d00 && o < 0x4d0c) return o == 0x4d08 ? 1 : 0;  // (the console's number: shut to a shop's game)
    }
    told(c, "reads", a, 0);
    return at(s.other[cpu] + (o & 0xffe));
}

u32 dsi_read32(Cpu &c, u32 a) {
    Ds &d = *c.ds;
    const u32 o = a & 0xfffc;
    if (!c.arm9) {
        if (o == 0x440c) {
            const u32 v = aes_out(d);
            if (d.dsi->aes.moving) aes_go(d);
            return v;
        }
        if (o == 0x4604) return d.dsi->mic_have ? d.dsi->mic_have-- : 0, 0;
        if (o >= 0x4800 && o < 0x4c00) return sd_read32(d, o >= 0x4a00, o & 0x1ff);
    }
    return dsi_read16(c, a) | (u32)dsi_read16(c, a + 2) << 16;
}

void dsi_write16(Cpu &c, u32 a, u16 v, u16 mask) {
    Ds &d = *c.ds;
    Dsi &s = *d.dsi;
    const int cpu = c.arm9 ? 0 : 1;
    const u32 o = a & 0xfffe, sh = (o & 2) * 8, v32 = (u32)v << sh, m32 = (u32)mask << sh;
    auto into = [&](u32 &w) { w = (w & ~m32) | (v32 & m32); };
    auto into16 = [&](u16 &w, u16 most) { w = (u16)((w & ~(mask & most)) | (v & mask & most)); };
    if (o < 0x4000) {
        if (!cpu) return;
        if (o == 0x218 || o == 0x21a) into(s.ie2), s.ie2 &= 0x7ff7;
        else if (o == 0x21c || o == 0x21e) s.if2 &= ~(v32 & m32);
        return look_irq2(d);
    }
    if (o < 0x4040) {
        switch (o & 0x3e) {
        case 0x00: return;
        case 0x04:
            into16(s.clk[cpu], 0x187);
            if (!cpu) clock_set(d);
            return;
        case 0x06: return into16(s.rst[cpu], cpu ? 0 : 1);
        case 0x08: case 0x0a: return into(s.ext[cpu]);
        case 0x10: return into16(s.mc, 0x0c);
        case 0x12: case 0x14: return cpu ? into16(s.mc_delay[(o & 0x3e) == 0x14], 0xffff) : void();
        case 0x20: return cpu ? into16(s.wl, 1) : void();
        default: return;
        }
    }
    if (o < 0x4064) {
        const auto before = std::make_pair(std::vector<u8>(s.slot, s.slot + 20), std::vector<u32>(&s.window[0][0], &s.window[0][0] + 6));
        if (o < 0x4054) {
            for (int k = 0; k < 2 && !cpu; k++) {
                const int i = (int)(o - 0x4040) + k, bit = i < 4 ? i : i + 4;  // (bits 0-3 A, 8-15 B, 16-23 C)
                if ((mask >> (8 * k) & 0xff) && !(s.protect >> bit & 1)) s.slot[i] = (u8)(v >> (8 * k)) & (i < 4 ? 0x8d : 0x9f);
            }
        } else if (o < 0x4060) into(s.window[cpu][(o - 0x4054) / 4]);
        else if (cpu) into(s.protect);
        if (memcmp(before.first.data(), s.slot, 20) || memcmp(before.second.data(), &s.window[0][0], 24)) map_memory(d);
        return;
    }
    if (o >= 0x4100 && o < 0x4174) {
        if (o < 0x4104) return into(s.dma_all[cpu]);
        const int ch = (int)(o - 0x4104) / 0x1c, r = (int)((o - 0x4104) % 0x1c / 4);
        Ndma &m = s.dma[cpu][ch];
        u32 *w[6] = {&m.src, &m.dst, &m.total, &m.block, &m.timing, &m.fill};
        if (r < 6) return into(*w[r]);
        u32 cnt = m.cnt;
        into(cnt);
        if (sh) ndma_control(c, ch, cnt);
        else m.cnt = cnt;
        return;
    }
    if (cpu) {
        if (o >= 0x4400 && o < 0x4500) return aes_write(d, o & 0xfc, v32, m32);
        if (o == 0x4500) {
            if (mask & 0xff) s.i2c_data = (u8)v;
            if (mask >> 8) i2c_go(d, (u8)(v >> 8));
            return;
        }
        if (o == 0x4600) {
            const bool was = s.mic & 0x8000;
            into16(s.mic, 0xe00f);
            if (v & mask & 0x1000) s.mic_have = 0;
            if ((s.mic & 0x8000) && !was) s.mic_have = 0, s.mic_at = d.sys_cycles + 8192, dsi_soon(d, s.mic_at);
            return;
        }
        if (o == 0x4700) return into16(s.sndex, 0xe10f);
        if (o >= 0x4800 && o < 0x4c00) return sd_write16(d, o >= 0x4a00, o & 0x1ff, v, mask);
        if (o >= 0x4c00 && o < 0x4c06) {
            for (int k = 0; k < 2; k++)
                if (mask >> (8 * k) & 0xff) s.gpio[o - 0x4c00 + k] = (u8)(v >> (8 * k));
            return;
        }
    }
    told(c, "writes", a, v);
    u8 *p = s.other[cpu] + (o & 0xffe);
    for (int k = 0; k < 2; k++)
        if (mask >> (8 * k) & 0xff) p[k] = (u8)(v >> (8 * k));
}

bool dsi_write32(Cpu &c, u32 a, u32 v) {
    Ds &d = *c.ds;
    const u32 o = a & 0xfffc;
    if (c.arm9) return false;
    if (o >= 0x4400 && o < 0x4500) return aes_write(d, o & 0xfc, v, ~0u), true;
    if (o >= 0x4800 && o < 0x4c00) return sd_write32(d, o >= 0x4a00, o & 0x1ff, v), true;
    return false;
}

// ---------------------------------------------------------------- the BIOS's: SHA-1 and RSA
// SHA-1's state in the game's memory: five words, the length in bits (its low half first), 64 bytes not used yet, and how many
static void sha_load(Cpu &c, u32 at, Sha1 &s, u8 *buf, u32 &n, u64 &bits) {
    for (int i = 0; i < 5; i++) s.h[i] = rd32(c, at + i * 4);
    bits = rd32(c, at + 0x14) | (u64)rd32(c, at + 0x18) << 32;
    n = rd32(c, at + 0x5c) & 63;
    for (u32 i = 0; i < 64; i++) buf[i] = rd8(c, at + 0x1c + i);
}
static void sha_keep(Cpu &c, u32 at, const Sha1 &s, const u8 *buf, u32 n, u64 bits) {
    for (int i = 0; i < 5; i++) wr32(c, at + i * 4, s.h[i]);
    wr32(c, at + 0x14, (u32)bits), wr32(c, at + 0x18, (u32)(bits >> 32));
    for (u32 i = 0; i < 64; i++) wr8(c, at + 0x1c + i, buf[i]);
    wr32(c, at + 0x5c, n);
}
static void sha_more(Sha1 &s, u8 *buf, u32 &n, u8 v) {
    buf[n++] = v;
    if (n == 64) s.block(buf), n = 0;
}

bool dsi_swi(Cpu &c, u32 swi) {
    u32 *r = c.r;
    Sha1 s;
    u8 buf[64] = {};
    u32 n = 0;
    u64 bits = 0;
    switch (swi) {
    case 0x01: case 0x02: case 0x19: return bios_swi(c, swi == 1 ? 0x11 : 0x12);  // LZ77 through the game's own readers, which read memory
    case 0x20: return r[0] = 1, true;  // (RSA's working memory: none needed)
    case 0x21:
    case 0x22:
    case 0x23: {  // RSA: what a signature holds, the padding taken off
        const u32 dst = swi == 0x21 ? rd32(c, r[1]) : r[1], src = swi == 0x21 ? rd32(c, r[1] + 4) : r[2], key = swi == 0x21 ? rd32(c, r[1] + 8) : r[3];
        u8 k[128], in[128], out[128];
        for (u32 i = 0; i < 128; i++) k[i] = rd8(c, key + i), in[i] = rd8(c, src + i);
        c.budget -= 100000;
        if (dsi_font_sum(in, out)) {  // (our own file of fonts, that nobody signed)
            for (u32 i = 0; i < 20; i++) wr8(c, dst + i, out[i]);
            if (swi == 0x21) wr32(c, r[2], 20);
            return r[0] = 1, true;
        }
        u32 at = 2;
        const bool ok = rsa_1024(k, in, out) && !out[0] && out[1] == 1;
        while (ok && at < 127 && out[at] == 0xff) at++;
        if (ok && !out[at]) {
            at++;
            if (swi == 0x23 && at + 35 == 128) at += 15;  // (the kind of sum, before the sum)
            for (u32 i = at; i < 128; i++) wr8(c, dst + i - at, out[i]);
            if (swi == 0x21) wr32(c, r[2], 128 - at);
            r[0] = 1;
        } else r[0] = 0;
        return true;
    }
    case 0x24:
        sha_keep(c, r[0], s, buf, 0, 0);
        if (!rd32(c, r[0] + 0x60)) wr32(c, r[0] + 0x60, 0);
        return true;
    case 0x25:
        sha_load(c, r[0], s, buf, n, bits);
        for (u32 i = 0; i < r[2]; i++) sha_more(s, buf, n, rd8(c, r[1] + i));
        sha_keep(c, r[0], s, buf, n, bits + (u64)r[2] * 8);
        c.budget -= r[2] / 2;
        return true;
    case 0x26:
    case 0x27: {
        const u32 to = r[0];
        if (swi == 0x26) sha_load(c, r[1], s, buf, n, bits);
        else {
            for (u32 i = 0; i < r[2]; i++) sha_more(s, buf, n, rd8(c, r[1] + i));
            bits = (u64)r[2] * 8;
            c.budget -= r[2] / 2;
        }
        sha_more(s, buf, n, 0x80);
        while (n != 56) sha_more(s, buf, n, 0);
        for (int i = 7; i >= 0; i--) sha_more(s, buf, n, (u8)(bits >> (8 * i)));
        for (u32 i = 0; i < 20; i++) wr8(c, to + i, (u8)(s.h[i / 4] >> (24 - 8 * (i % 4))));
        r[0] = 1;
        return true;
    }
    case 0x28: {
        bool same = true;
        for (u32 i = 0; i < 20; i++) same = same && rd8(c, r[0] + i) == rd8(c, r[1] + i);
        r[0] = same;
        return true;
    }
    }
    return false;
}

}  // namespace ds
