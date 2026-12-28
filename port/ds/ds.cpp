// The DS as a whole: loading the game's card image, starting it the way the firmware does (direct boot), and the frame: 263 lines of
// 2130 system cycles, the processors taking turns in short slices, with the display, DMA and timers between.
#include "dsi.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef DS_PROF
#include <chrono>
#endif

namespace ds {

void log(const char *fmt, ...) {
    va_list ap;
#ifdef DS_NET  // (two of them side by side: when, by the clock both have)
    fprintf(stderr, "%.2f ", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count());
#endif
#ifdef DS_SEAT  // (the second DS at this console: its lines whole, among the first's)
    char line[512] = "(2) ";
    va_start(ap, fmt);
    vsnprintf(line + 4, sizeof line - 4, fmt, ap);
    va_end(ap);
    fputs(line, stderr);
    return;
#endif
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

void raise_irq(Cpu &c, int bit) {
    c.iflags |= 1u << bit;
    c.idle = false;
    if (Ds &d = *c.ds; d.long9 && !c.arm9) d.cut = true;  // (its turn now)
}

template <class V> static u16 rd16le(const V &v, u32 o) { return o + 2 <= v.size() ? (u16)(v[o] | v[o + 1] << 8) : 0; }
template <class V> static u32 rd32le(const V &v, u32 o) { return o + 4 <= v.size() ? (u32)(v[o] | v[o + 1] << 8 | v[o + 2] << 16 | (u32)v[o + 3] << 24) : 0; }

bool load_rom(Ds &d, const std::string &path, std::string *err) {
    if (!d.rom.open(path.c_str())) {
        *err = "can't open " + path;
        return false;
    }
    if (d.rom.size() < 0x200) {
        *err = "too small for a DS card image";
        return false;
    }
    return open_secure_area(d.rom, err) && dsi_load(d, err);
}

static void *zalloc(size_t n) {
    void *p = calloc(1, n);
    if (!p) abort();
    return p;
}

void reset(Ds &d) {
    if (const u32 mask = d.dsi ? 0xffffff : 0x3fffff; !d.main_ram || d.ram_mask != mask) {
        free(d.main_ram);
        d.main_ram = (u8 *)zalloc(mask + 1), d.ram_mask = mask;
    }
    if (d.dsi) dsi_reset(d);
    if (!d.swram) {
        d.swram = (u8 *)zalloc(0x8000);
        d.wram7 = (u8 *)zalloc(0x10000);
        d.itcm = (u8 *)zalloc(0x8000);
        d.dtcm = (u8 *)zalloc(0x4000);
        d.palette = (u8 *)zalloc(0x800);
        d.oam = (u8 *)zalloc(0x800);
        d.vram = (u8 *)zalloc(0xa4000);
        d.bios9 = (u8 *)zalloc(0x8000);
        d.bios7 = (u8 *)zalloc(0x4000);
        d.c9.pt = (u8 **)zalloc(sizeof(u8 *) << 20);
        d.c9.ptx = (const u8 **)zalloc(sizeof(u8 *) << 20);
        d.c7.pt = (u8 **)zalloc(sizeof(u8 *) << 20);
        d.c7.ptx = (const u8 **)zalloc(sizeof(u8 *) << 20);
        d.f2d = (Frame2D *)zalloc(sizeof(Frame2D));
        d.sent = (Sent2D *)zalloc(sizeof(Sent2D));
    }
#ifdef DS_JIT
    jit_init(d);
#endif
    cpu_reset(d.c9, true, &d);
    cpu_reset(d.c7, false, &d);
    bios_init(d);
    firmware_build(d);
    d.sys_cycles = 0;
    wifi_reset(d);
    gpu3d_reset(d);
    spu_reset();

    const Rom &r = d.rom;
    char title[17] = {};
    r.read(0, (u8 *)title, 16);
    const u32 a9off = rd32le(r, 0x20), a9entry = rd32le(r, 0x24), a9ram = rd32le(r, 0x28), a9size = rd32le(r, 0x2c);
    const u32 a7off = rd32le(r, 0x30), a7entry = rd32le(r, 0x34), a7ram = rd32le(r, 0x38), a7size = rd32le(r, 0x3c);
    log("[ds] %.12s %.4s: ARM9 %x bytes at %08x (start %08x), ARM7 %x bytes at %08x (start %08x)\n", title, title + 12,
        a9size, a9ram, a9entry, a7size, a7ram, a7entry);

    // the processors' state as the firmware leaves it
    Cpu &c9 = d.c9, &c7 = d.c7;
    c9.cp15_ctrl = 0x00052078;
    c9.dtcm_reg = 0x0300000a, c9.dtcm_base = 0x03000000, c9.dtcm_size = 0x4000;
    c9.itcm_reg = 0x00000020, c9.itcm_size = 0x02000000;
    d.wramcnt = 3;
    memset(d.vramcnt, 0, sizeof d.vramcnt);
    map_memory(d);

    // the two programs, where the header says, through the processors' own maps (the ARM7's may be in its own WRAM)
    for (u32 i = 0; i < a9size && a9off + i < r.size(); i++) wr8(c9, a9ram + i, r[a9off + i]);
    for (u32 i = 0; i < a7size && a7off + i < r.size(); i++) wr8(c7, a7ram + i, r[a7off + i]);

    // what the firmware leaves in main RAM: the card's header, its chip ID, the user's settings
    auto w32 = [&](u32 a, u32 v) { wr32(c9, a, v); };
    auto w16 = [&](u32 a, u16 v) { wr16(c9, a, v); };
    for (u32 i = 0; i < 0x170; i++) wr8(c9, 0x027ffe00 + i, r[i]);
    u32 mb = 1;
    while (mb * 0x100000 < r.size()) mb <<= 1;
    const u32 chip = 0xc2 | ((mb - 1) & 0xff) << 8;
    w32(0x027ff800, chip);
    w32(0x027ff804, chip);
    w32(0x027ffc00, chip);
    w32(0x027ffc04, chip);
    w16(0x027ff808, rd16le(r, 0x15e));
    w16(0x027ff80a, rd16le(r, 0x6c));
    w16(0x027ff850, 0x5835);
    w16(0x027ffc10, 0x5835);
    w16(0x027ffc30, 0xffff);
    w16(0x027ffc40, 0x0001);
    w32(0x027ff864, 0);
    w32(0x027ff868, (u32)rd16le(d.firmware, 0x20) << 3);
    w16(0x027ff874, rd16le(d.firmware, 0x26));
    w16(0x027ff876, rd16le(d.firmware, 0x04));
    for (u32 i = 0; i < 0x70; i++) wr8(c9, 0x027ffc80 + i, d.firmware[0x3ff00 + i]);

    // registers
    c9.r[12] = c9.r[14] = c9.r[15] = a9entry;
    c7.r[12] = c7.r[14] = c7.r[15] = a7entry;
    c9.cpsr = M_SYS | 0xc0;
    c7.cpsr = M_SYS | 0xc0;
    c9.r[13] = 0x03002f7c, c9.bank13[0] = 0x03002f7c, c9.bank13[2] = 0x03003f80, c9.bank13[3] = 0x03003fc0;
    c7.r[13] = 0x0380fd80, c7.bank13[0] = 0x0380fd80, c7.bank13[2] = 0x0380ff80, c7.bank13[3] = 0x0380ffc0;
    d.postflg9 = d.postflg7 = 1;
    d.powcnt1 = 0x820f;
    d.powcnt2 = 1;
    d.exmemcnt = 0x6000;
    d.keyinput = 0x3ff;
    d.extkeyin = 0x7f & ~0x80;
    d.ipcsync9 = d.ipcsync7 = 0;
    d.fifocnt9 = d.fifocnt7 = 0x0101;
    d.f9to7.clear(), d.f7to9.clear();
    d.romctrl = 0x00586000;
    d.vcount = 0;
    d.frame = 0;
    for (int i = 0; i < 4; i++) {
        d.tm9[i] = Timer{};
        d.tm7[i] = Timer{};
        d.dma9[i] = Dma{};
        d.dma7[i] = Dma{};
    }
    c9.timers_at = c7.timers_at = 0;
    vram_stamp(d, -1);
    d.div_due = d.sqrt_due = true;
    if (d.dsi) dsi_boot(d);
}

#ifdef DS_PROF
double prof_ms[8];  // ARM9, ARM7, 2D, 3D, sound, DMA to the geometry FIFO, other DMA (the profiling build: DS_PROF)
unsigned long long prof_n[4];  // DMA runs to the FIFO and their words; other DMA runs and their units
struct ProfT { int i; std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  ~ProfT() { prof_ms[i] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); } };
#define PROF(i) ProfT prof_##i{i}
#else
#define PROF(i)
#endif

// ---------------------------------------------------------------- DMA
// The ARM9's own fast memories (TCM) aren't on the bus: a DMA finds what is under them. A game that clears "address 0" this way clears nothing,
// and not its own code in the ITCM.
static bool dma_meets_tcm(const Ds &d, u32 from, int step, u32 n) {
    const s64 end = (s64)from + (s64)step * (n - 1), lo = std::min<s64>(from, end), hi = std::max<s64>(from, end);
    return lo < 0x02000000 || ((d.c9.cp15_ctrl & (1u << 16)) && lo < (s64)d.c9.dtcm_base + d.c9.dtcm_size && hi >= d.c9.dtcm_base);
}
static bool dma_place(const Ds &d, u32 &a) {  // the address without them; false: nothing is there
    if (a < 0x02000000) return false;
    if (!(d.c9.cp15_ctrl & (1u << 16)) || a - d.c9.dtcm_base >= d.c9.dtcm_size) return true;
    if (d.dsi) return dsi_dma_place(a);
    a ^= 0x800000;  // (main memory and the shared one repeat all along their 16 MB: the same place, away from the DTCM)
    return (a >> 24) == 2 || (a >> 24) == 3;
}
// Forward and between memories, a piece of a page at a time; false: not all of it is memory, or it is over itself
static bool dma_copy(Cpu &c, u32 s, u32 t, u32 bytes) {
    const auto each = [&](auto &&go) {
        for (u32 at = 0; at < bytes;) {
            const u32 a = s + at, b = t + at, k = std::min(bytes - at, 0x1000 - std::max(a & 0xfff, b & 0xfff));
            const u8 *from = c.pt[a >> 12];
            u8 *to = c.jc.ptw[b >> 12];
            if (!from || !to || !go(to + (b & 0xfff), from + (a & 0xfff), k)) return false;
            at += k;
        }
        return true;
    };
    if (!each([&](u8 *to, const u8 *from, u32) { return (u64)(to - from) + bytes > 2 * (u64)bytes; })) return false;  // (this far apart, or more)
    return each([](u8 *to, const u8 *from, u32 k) { return memcpy(to, from, k), true; });
}
static void dma_run(Cpu &c, int ch) {
    Ds &d = *c.ds;
    Dma &m = (c.arm9 ? d.dma9 : d.dma7)[ch];
#ifdef DS_PROF
    const bool to_fifo = c.arm9 && ((m.cnt >> 27) & 7) == 7;
    ProfT prof_dma{to_fifo ? 5 : 6};
    prof_n[to_fifo ? 0 : 2]++, prof_n[to_fifo ? 1 : 3] += m.left;
#endif
    const bool word = (m.cnt >> 26) & 1;
    const u32 dctl = (m.cnt >> 21) & 3, sctl = (m.cnt >> 23) & 3;
    const u32 unit = word ? 4 : 2;
    const int sstep = sctl == 0 ? (int)unit : sctl == 1 ? -(int)unit : 0;
    const int dstep = (dctl == 0 || dctl == 3) ? (int)unit : dctl == 1 ? -(int)unit : 0;
    u32 n = m.left;
    const u32 mode = c.arm9 ? (m.cnt >> 27) & 7 : ((m.cnt >> 28) & 3);
    // (a card transfer moves a word at a time, as the card has it ready: all of it at once here)
    u32 s = m.cur_src, t = m.cur_dst;
    if (c.arm9 && mode == 2 && dstep > 0 && (t >> 24 == 5 || t >> 24 == 6)) gpu2d_sent(d, t & ~(unit - 1), n * unit);
    if (c.arm9 && n && (dma_meets_tcm(d, s, sstep, n) || dma_meets_tcm(d, t, dstep, n))) {
        for (u32 i = 0; i < n; i++, s += sstep, t += dstep) {
            u32 a = s, b = t;
            const u32 v = !dma_place(d, a) ? 0 : word ? rd32(c, a) : rd16(c, a);
            if (!dma_place(d, b)) continue;
            if (word) wr32(c, b, v);
            else wr16(c, b, (u16)v);
        }
    } else if (word && c.arm9 && dstep == 0 && (t >> 24) == 4 && (t & 0xffffff) >= 0x400 && (t & 0xffffff) < 0x440) {
        // into the geometry FIFO (games send their 3D this way, tens of thousands of words a frame): straight there
        for (u32 i = 0; i < n;) {
            const u32 k = sstep > 0 ? std::min(n - i, (0x1000 - (s & 0xffc)) / 4) : 1;
            if (const u8 *p = c.pt[(s & ~3u) >> 12]; p && k > 1) gpu3d_fifo_run((const u32 *)(p + (s & 0xffc)), k), s += k * 4, i += k;
            else gpu3d_fifo_push(rd32(c, s)), s += sstep, i++;
        }
        c.writes += n;
    } else if (n >= 8 && sstep > 0 && dstep > 0 && dma_copy(c, s & ~(unit - 1), t & ~(unit - 1), n * unit)) {
        c.writes += n, s += n * unit, t += n * unit;
    } else if (word) {
        for (u32 i = 0; i < n; i++, s += sstep, t += dstep) wr32(c, t, rd32(c, s));
    } else {
        for (u32 i = 0; i < n; i++, s += sstep, t += dstep) wr16(c, t, rd16(c, s));
    }
    m.cur_src = s;
    m.cur_dst = t;
    c.budget -= n / 2;  // (a rough cost)
    if (m.cnt & 0x40000000) raise_irq(c, 8 + ch);
    const bool repeat = (m.cnt >> 25) & 1;
    if (repeat && mode != 0) {
        m.left = m.cnt & (c.arm9 ? 0x1fffff : (ch == 3 ? 0xffff : 0x3fff));
        if (!m.left) m.left = c.arm9 ? 0x200000 : (ch == 3 ? 0x10000 : 0x4000);
        if (dctl == 3) m.cur_dst = m.dst & (c.arm9 ? 0x0ffffffe : 0x07fffffe);
    } else {
        m.cnt &= ~0x80000000u;
        m.active = false;
    }
    (void)d;
}

void dma_write_cnt(Cpu &c, int ch) {
    Ds &d = *c.ds;
    Dma &m = (c.arm9 ? d.dma9 : d.dma7)[ch];
    const bool on = m.cnt >> 31;
    if (!on) {
        m.active = false;
        return;
    }
    if (m.active) return;  // (already running: a write to its control that keeps it on)
    m.active = true;
    m.cur_src = m.src & (c.arm9 ? 0x0ffffffe : (ch == 0 ? 0x07fffffe : 0x0ffffffe));
    m.cur_dst = m.dst & (c.arm9 ? 0x0ffffffe : (ch == 3 ? 0x0ffffffe : 0x07fffffe));
    m.left = m.cnt & (c.arm9 ? 0x1fffff : (ch == 3 ? 0xffff : 0x3fff));
    if (!m.left) m.left = c.arm9 ? 0x200000 : (ch == 3 ? 0x10000 : 0x4000);
    const u32 mode = c.arm9 ? (m.cnt >> 27) & 7 : ((m.cnt >> 28) & 3);
    if (mode == 0) dma_run(c, ch);
    else if (c.arm9 && mode == 7) {  // the geometry FIFO takes everything at once here, unless it waits for the vblank
        if (gpu3d_fifo_takes()) dma_run(c, ch);
    }
    else if (c.arm9 && mode == 5 && d.rom_left) dma_run(c, ch);
    else if (!c.arm9 && mode == 2 && d.rom_left) dma_run(c, ch);
}

void dma_trigger(Cpu &c, int mode) {
    Ds &d = *c.ds;
    Dma *dm = c.arm9 ? d.dma9 : d.dma7;
    for (int ch = 0; ch < 4; ch++) {
        Dma &m = dm[ch];
        if (!m.active) continue;
        const u32 mm = c.arm9 ? (m.cnt >> 27) & 7 : ((m.cnt >> 28) & 3);
        if ((int)mm == mode) dma_run(c, ch);
    }
    if (d.dsi) {  // (and the new ones, by their own numbers)
        static const u8 k_new[8] = {0xff, 6, 7, 8, 9, 4, 0xff, 0x0a};
        if (c.arm9 && mode == 7) dsi_geometry(d);
        else ndma_start(c, c.arm9 ? k_new[mode & 7] : mode == 1 ? 6 : 4);
    }
}

// ---------------------------------------------------------------- timers
static const int PRESCALE[4] = {0, 6, 8, 10};

void timers_catch_up(Cpu &c) {
    Timer *tm = c.arm9 ? c.ds->tm9 : c.ds->tm7;
    const u64 now = c.cycles;
    u32 overflows_prev = 0;
    u64 next = ~0ull;
    for (int i = 0; i < 4; i++) {
        Timer &t = tm[i];
        u32 overflows = 0;
        if (!(t.ctrl & 0x80)) {
            t.last = now;
            overflows_prev = 0;
            continue;
        }
        u64 ticks;
        if (i && (t.ctrl & 4)) {
            ticks = overflows_prev;
        } else {
            const int sh = PRESCALE[t.ctrl & 3];
            ticks = (now >> sh) - (t.last >> sh);
        }
        t.last = now;
        if (ticks) {
            u64 v = t.counter + ticks;
            if (v > 0xffff) {
                const u64 span = 0x10000 - t.reload, over = v - 0x10000;
                overflows = (u32)(1 + over / span);
                v = t.reload + over % span;
            }
            t.counter = (u32)v;
            if (overflows && (t.ctrl & 0x40)) raise_irq(c, 3 + i);
        }
        overflows_prev = overflows;
        // (one that counts another's overflows changes only with it. One whose overflows nobody is told of can wait to be read)
        if ((!i || !(t.ctrl & 4)) && ((t.ctrl & 0x40) || (i < 3 && (tm[i + 1].ctrl & 0x84) == 0x84))) {
            const int sh = PRESCALE[t.ctrl & 3];
            next = std::min(next, ((now >> sh) + (0x10000 - t.counter)) << sh);
        }
    }
    c.timers_at = next;
}

u16 timer_read(Cpu &c, int i) {
    timers_catch_up(c);
    return (u16)(c.arm9 ? c.ds->tm9 : c.ds->tm7)[i].counter;
}

void timer_write(Cpu &c, int i, u16 ctrl) {
    timers_catch_up(c);
    Timer &t = (c.arm9 ? c.ds->tm9 : c.ds->tm7)[i];
    if (!(t.ctrl & 0x80) && (ctrl & 0x80)) t.counter = t.reload;
    t.ctrl = ctrl & 0xc7;
    t.last = c.cycles;
    c.timers_at = 0;  // (worked out again at the slice's end)
}

// ---------------------------------------------------------------- the frame
static inline bool asleep(const Cpu &c) { return c.idle || (c.halted && !irq_pending(c)); }
static inline void run_cpu(Cpu &c, s64 cycles) {
    c.budget += cycles;
    if (!asleep(c)) cpu_run(c);
    else if (c.idle || c.budget > 0) c.cycles += c.budget, c.budget = 0;
}
// The two processors go in turns of 64 cycles, so that each sees soon what the other did. While both are asleep nothing happens until a timer,
// the wireless chip or the line's next event: all of it is one turn. While only the ARM7 is (most of a frame), the ARM9's turn is as long,
// and ends at once if it wakes the ARM7 (raise_irq) or fills the geometry's queue (gpu3d_write)
static const s64 SLICE = 64;
static inline s64 turn(const Ds &d, s64 cycles, bool stalled) {  // whole turns, to the one where something happens
    s64 n = (s64)std::min(std::min(d.wifi_next, d.dsi_next) - d.sys_cycles, (u64)cycles);
    const u64 c9 = d.c9.cycles + (stalled ? 0 : d.c9.budget), c7 = d.c7.cycles + d.c7.budget;
    if (d.c9.timers_at < c9 + (u64)n) n = (s64)(d.c9.timers_at - c9);
    if (d.c7.timers_at < c7 + (u64)n) n = std::min(n, (s64)(d.c7.timers_at - c7));
    return n <= SLICE ? std::min(SLICE, cycles) : std::min((n + SLICE - 1) / SLICE * SLICE, cycles);
}
static void run_cycles(Ds &d, s64 cycles) {
    while (cycles > 0) {
        const bool stalled = gpu3d_stalled(), sleeps = asleep(d.c7);
        s64 n = std::min(cycles, SLICE), nap = 0;
        if (sleeps && (stalled || d.c9.jc.on || asleep(d.c9))) n = turn(d, cycles, stalled);
        if (__builtin_expect(stalled, 0)) d.c9.cycles += n;
        else {
            PROF(0);
            const bool alone = n > SLICE && !asleep(d.c9);
            d.long9 = alone, d.cut = false, d.cut_left = 0;
            run_cpu(d.c9, n);
            d.long9 = d.cut = false;
            if (alone) n -= d.cut_left, nap = std::max<s64>(n - SLICE, 0);
        }
        if (nap) d.c7.cycles += nap;  // (asleep until what woke it)
        { PROF(1); run_cpu(d.c7, n - nap); }
        if (d.c9.cycles >= d.c9.timers_at) timers_catch_up(d.c9);
        if (d.c7.cycles >= d.c7.timers_at) timers_catch_up(d.c7);
        d.sys_cycles += (u64)n;
        if (d.sys_cycles >= d.wifi_next) wifi_run(d);
        if (d.sys_cycles >= d.dsi_next) dsi_run(d);
        cycles -= n;
    }
}

static void line_start(Ds &d) {
    { PROF(4); spu_run(d, 2130); }  // (the line before)
    d.c9.idle = d.c7.idle = false;  // (a wait loop looks again at least twice a line: see cpu_run)
    for (int s = 0; s < 2; s++) {
        Cpu &c = s ? d.c7 : d.c9;
        u16 &st = d.dispstat[s];
        st &= ~2;  // hblank over
        const u32 lyc = (st >> 8) | ((st & 0x80) << 1);
        if (d.vcount == lyc && (st & 0x20)) raise_irq(c, 2);
        if (d.vcount == 192) {
            if (st & 8) raise_irq(c, 0);
            dma_trigger(c, 1);
        }
    }
    if (d.vcount == 192) {
        { PROF(2); gpu2d_frame(d); }  // (before the 3D draws the next picture: this frame showed the last one)
        PROF(3);
        gpu3d_vblank(d);
    }
    if (d.vcount == 214) gpu3d_late(d);
    if (d.vcount == 0) {
        // display start: DMA mode 3 (ARM9)
        dma_trigger(d.c9, 3);
    }
}

static void hblank(Ds &d) {
    d.c9.idle = d.c7.idle = false;
    for (int s = 0; s < 2; s++) {
        Cpu &c = s ? d.c7 : d.c9;
        u16 &st = d.dispstat[s];
        st |= 2;
        if (st & 0x10) raise_irq(c, 1);
    }
    gpu3d_fifo_irq(d);
    if (d.vcount < 192) {
        for (Dma &m : d.dma9) {  // DMA mode 4: the line's 256 pixels, to the display
            if (!m.active || ((m.cnt >> 27) & 7) != 4) continue;
            u16 px[256];
            for (u16 &v : px) v = rd16(d.c9, m.cur_src), m.cur_src += 2;
            gpu2d_main_line(d, d.vcount, px);
            if (d.vcount == 191 && !((m.cnt >> 25) & 1)) m.active = false, m.cnt &= ~0x80000000u;
            break;
        }
        gpu2d_line(d, d.vcount);
        dma_trigger(d.c9, 2);
    }
}

void run_frame(Ds &d) {
    for (int line = 0; line < 263; line++) {
        d.vcount = (u16)line;
        line_start(d);
        run_cycles(d, 1536);
        hblank(d);
        run_cycles(d, 2130 - 1536);
    }
    d.frame++;
    d.fb_ready = true;
    if (d.dsi && d.dsi->again) dsi_again(d);
}

// The recompiled ARM9 keeps the time (recomp.cpp): the rest of the machine is brought up to it, a slice at a time
void sys_start(Ds &d) {
    d.vcount = 0;
    d.sys_pos = 0;
    line_start(d);
}

void sys_advance(Ds &d, s64 cycles) {
    while (cycles > 0) {
        const int next = d.sys_pos < 1536 ? 1536 : 2130;
        s64 n = next - d.sys_pos;
        if (n > cycles) n = cycles;
        if (n > 64) n = 64;
        d.c9.cycles += n;
        d.c7.budget += n;
#ifdef DS_RECOMP7
        { PROF(1); arm7_run(d); }  // (the ARM7 as C too: recomp7.cpp)
#else
        { PROF(1); cpu_run(d.c7); }
#endif
        if (d.c9.cycles >= d.c9.timers_at) timers_catch_up(d.c9);
        if (d.c7.cycles >= d.c7.timers_at) timers_catch_up(d.c7);
        d.sys_pos += (int)n;
        d.sys_cycles += (u64)n;
        if (d.sys_cycles >= d.wifi_next) wifi_run(d);
        if (d.sys_cycles >= d.dsi_next) dsi_run(d);
        cycles -= n;
        if (d.sys_pos == 1536) hblank(d);
        if (d.sys_pos == 2130) {
            d.sys_pos = 0;
            if (++d.vcount == 263) {
                d.vcount = 0;
                d.frame++;
                d.fb_ready = true;
                if (d.frame_end) d.frame_end(d);
            }
            line_start(d);
        }
    }
}

}  // namespace ds
