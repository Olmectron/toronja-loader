// The two processors' address maps, as page tables of 4 KB pages, and their I/O registers.
#include "dsi.h"
#include "nap.h"

#include <algorithm>
#include <atomic>

namespace ds {

static const u32 BANK_OFF[9] = {0x00000, 0x20000, 0x40000, 0x60000, 0x80000, 0x90000, 0x94000, 0x98000, 0xa0000};
static const u32 BANK_SIZE[9] = {0x20000, 0x20000, 0x20000, 0x20000, 0x10000, 0x4000, 0x4000, 0x8000, 0x4000};
static const u32 NONE = ~0u;

void vram_stamp(Ds &d, int bank) {
    static std::atomic<u32> last{0};  // (never the same twice, for whichever DS)
    for (int b = 0; b < 9; b++)
        if (bank < 0 || b == bank) d.bank_stamp[b] = ++last;
}

// each bank's place, from its VRAMCNT: the 16 KB pieces of each region it covers
static void map_vram(Ds &d) {
    std::fill(std::begin(d.map_lcdc), std::end(d.map_lcdc), NONE);
    std::fill(std::begin(d.map_bga), std::end(d.map_bga), NONE);
    std::fill(std::begin(d.map_bgb), std::end(d.map_bgb), NONE);
    std::fill(std::begin(d.map_obja), std::end(d.map_obja), NONE);
    std::fill(std::begin(d.map_objb), std::end(d.map_objb), NONE);
    std::fill(std::begin(d.map_bgext_a), std::end(d.map_bgext_a), NONE);
    std::fill(std::begin(d.map_bgext_b), std::end(d.map_bgext_b), NONE);
    std::fill(std::begin(d.map_tex), std::end(d.map_tex), NONE);
    std::fill(std::begin(d.map_texpal), std::end(d.map_texpal), NONE);
    std::fill(std::begin(d.map_arm7), std::end(d.map_arm7), NONE);
    d.map_objext_a = d.map_objext_b = NONE;
    auto put = [](u32 *map, int n, u32 start16, u32 bank) {  // the bank over map[start16...]
        const u32 pieces = BANK_SIZE[bank] >> 14 ? BANK_SIZE[bank] >> 14 : 1;
        for (u32 i = 0; i < pieces; i++)
            if ((int)(start16 + i) < n) map[start16 + i] = BANK_OFF[bank] + i * 0x4000;
    };
    for (u32 b = 0; b < 9; b++) {
        const u8 cnt = d.vramcnt[b < 7 ? b : b + 1];  // (0x247 is WRAMCNT: H and I are at 0x248, 0x249)
        if (!(cnt & 0x80)) continue;
        const u32 mst = cnt & 7, ofs = (cnt >> 3) & 3;
        switch (b) {
        case 0:
        case 1:
            switch (mst & 3) {
            case 0: put(d.map_lcdc, 41, BANK_OFF[b] >> 14, b); break;
            case 1: put(d.map_bga, 32, ofs * 8, b); break;
            case 2: put(d.map_obja, 16, (ofs & 1) * 8, b); break;
            case 3: d.map_tex[ofs] = BANK_OFF[b]; break;
            }
            break;
        case 2:
        case 3:
            switch (mst) {
            case 0: put(d.map_lcdc, 41, BANK_OFF[b] >> 14, b); break;
            case 1: put(d.map_bga, 32, ofs * 8, b); break;
            case 2: d.map_arm7[ofs & 1] = BANK_OFF[b]; break;
            case 3: d.map_tex[ofs] = BANK_OFF[b]; break;
            case 4:
                if (b == 2) put(d.map_bgb, 8, 0, b);
                else put(d.map_objb, 8, 0, b);
                break;
            }
            break;
        case 4:
            switch (mst) {
            case 0: put(d.map_lcdc, 41, BANK_OFF[b] >> 14, b); break;
            case 1: put(d.map_bga, 32, 0, b); break;
            case 2: put(d.map_obja, 16, 0, b); break;
            case 3:
                for (int i = 0; i < 4; i++) d.map_texpal[i] = BANK_OFF[b] + i * 0x4000;
                break;
            case 4:
                for (int i = 0; i < 4; i++) d.map_bgext_a[i] = BANK_OFF[b] + i * 0x2000;
                break;
            }
            break;
        case 5:
        case 6: {
            const u32 start = (ofs & 1) + (ofs >> 1) * 4;  // 16 KB pieces: 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1)
            switch (mst) {
            case 0: put(d.map_lcdc, 41, BANK_OFF[b] >> 14, b); break;
            case 1: put(d.map_bga, 32, start, b); break;
            case 2: put(d.map_obja, 16, start, b); break;
            case 3: d.map_texpal[start] = BANK_OFF[b]; break;
            case 4:
                d.map_bgext_a[(ofs & 1) * 2] = BANK_OFF[b];
                d.map_bgext_a[(ofs & 1) * 2 + 1] = BANK_OFF[b] + 0x2000;
                break;
            case 5: d.map_objext_a = BANK_OFF[b]; break;
            }
            break;
        }
        case 7:
            switch (mst & 3) {
            case 0: put(d.map_lcdc, 41, BANK_OFF[b] >> 14, b); break;
            case 1:  // (32 KB, seen again 64 KB on: games put their tiles there)
                put(d.map_bgb, 8, 0, b);
                for (int i = 0; i < 2; i++)
                    if (d.map_bgb[4 + i] == NONE) d.map_bgb[4 + i] = BANK_OFF[b] + i * 0x4000;
                break;
            case 2:
                for (int i = 0; i < 4; i++) d.map_bgext_b[i] = BANK_OFF[b] + i * 0x2000;
                break;
            }
            break;
        case 8:
            switch (mst & 3) {
            case 0: put(d.map_lcdc, 41, BANK_OFF[b] >> 14, b); break;
            case 1:  // (16 KB, over 32 KB and again 64 KB on)
                for (int i : {2, 3, 6, 7})
                    if (d.map_bgb[i] == NONE) d.map_bgb[i] = BANK_OFF[b];
                break;
            case 2:  // (16 KB, over all of the 128 KB)
                for (int i = 0; i < 8; i++)
                    if (d.map_objb[i] == NONE) d.map_objb[i] = BANK_OFF[b];
                break;
            case 3: d.map_objext_b = BANK_OFF[b]; break;
            }
            break;
        }
    }
    d.banks_open = 0;
    auto opens = [&](const auto &map) {
        for (u32 m : map)
            if (m != NONE) d.banks_open |= 1u << k_bank_of[m >> 14];
    };
    opens(d.map_lcdc), opens(d.map_bga), opens(d.map_bgb), opens(d.map_obja), opens(d.map_objb), opens(d.map_arm7);
}

u8 *vram_at(Ds &d, const u32 *map, int pieces, u32 off) {
    const u32 m = map[(off >> 14) % pieces];
    return m == NONE ? nullptr : d.vram + m + (off & 0x3fff);
}

// the processors' pages of VRAM (0x06000000-0x06ffffff), from the banks' maps
static void vram_pages9(Ds &d) {
    u8 **pt = d.c9.pt;
    for (u32 a = 0x06000000; a < 0x07000000; a += 0x1000) {
        const u32 o = a & 0xffffff;
        u8 *p = nullptr;
        if (o < 0x200000) p = vram_at(d, d.map_bga, 32, o & 0x7ffff);
        else if (o < 0x400000) p = vram_at(d, d.map_bgb, 8, o & 0x1ffff);
        else if (o < 0x600000) p = vram_at(d, d.map_obja, 16, o & 0x3ffff);
        else if (o < 0x800000) p = vram_at(d, d.map_objb, 8, o & 0x1ffff);
        else if ((o & 0x1fffff) < 0xa4000) p = vram_at(d, d.map_lcdc, 41, o & 0xfffff);
        pt[a >> 12] = p;
    }
}
static void vram_pages7(Ds &d) {
    u8 **pt = d.c7.pt;
    for (u32 a = 0x06000000; a < 0x07000000; a += 0x1000) {
        const u32 m = d.map_arm7[(a >> 17) & 1];
        pt[a >> 12] = m == NONE ? nullptr : d.vram + m + (a & 0x1ffff);
    }
}

// A bank lent to the thread that makes a capture into it: its pages are away (null) in both processors' tables until it's done
static bool lent(const Ds &d, const u8 *p) {
    const u32 at = (u32)d.cap_bank * 0x20000;
    return p && p >= d.vram + at && p < d.vram + at + 0x20000;
}
static void take_lent(Ds &d) {
    for (Cpu *c : {&d.c9, &d.c7})
        for (u32 p = 0x6000; p < 0x7000; p++)
            if (lent(d, c->pt[p])) c->pt[p] = c->jc.ptw[p] = nullptr;
}
void vram_lend(Ds &d, int bank) {
    d.cap_bank = bank;
    __atomic_store_n(&d.cap_done, 0, __ATOMIC_RELAXED);
    take_lent(d);
}
void remap_vram(Ds &d);
bool vram_wait(Ds &d) {
    if (d.cap_bank < 0) return false;
    while (!__atomic_load_n(&d.cap_done, __ATOMIC_ACQUIRE)) dsnap::nap();
    d.cap_bank = -1;
    remap_vram(d);
    return true;
}

// VRAMCNT: only the VRAM pages again, not all four million (a game writes it every frame or more)
void remap_vram(Ds &d) {
    map_vram(d);
    vram_pages9(d);
    vram_pages7(d);
    for (u32 a = 0x06000000; a < 0x07000000; a += 0x1000) d.c9.ptx[a >> 12] = d.c9.pt[a >> 12], d.c7.ptx[a >> 12] = d.c7.pt[a >> 12];
    // (the DTCM over VRAM, where a game put it there)
    if (d.c9.cp15_ctrl & (1u << 16)) {
        const u32 size = std::max<u32>(d.c9.dtcm_size, 0x1000);
        for (u32 a = 0; a < size; a += 0x1000) {
            const u32 at = d.c9.dtcm_base + a;
            if ((at >> 24) == 6) d.c9.pt[at >> 12] = d.dtcm + (a & 0x3fff);
        }
    }
#ifdef DS_JIT
    jit_mapped(d, true);
#endif
    if (d.cap_bank >= 0) take_lent(d);
}

void map_memory(Ds &d) {
    map_vram(d);
    // ---- ARM9
    u8 **pt = d.c9.pt;
    const u8 **px = d.c9.ptx;
    for (u32 p = 0; p < (1u << 20); p++) pt[p] = nullptr;
    for (u32 a = 0x02000000; a < 0x03000000; a += 0x1000) pt[a >> 12] = d.main_ram + (a & d.ram_mask);
    for (u32 a = 0x03000000; a < 0x04000000; a += 0x1000) {
        switch (d.wramcnt & 3) {
        case 0: pt[a >> 12] = d.swram + (a & 0x7fff); break;
        case 1: pt[a >> 12] = d.swram + 0x4000 + (a & 0x3fff); break;
        case 2: pt[a >> 12] = d.swram + (a & 0x3fff); break;
        default: pt[a >> 12] = nullptr; break;
        }
    }
    for (u32 a = 0x05000000; a < 0x06000000; a += 0x1000) pt[a >> 12] = d.palette + (a & 0x7ff & ~0xfffu);
    for (u32 a = 0x07000000; a < 0x08000000; a += 0x1000) pt[a >> 12] = d.oam + (a & 0x7ff & ~0xfffu);
    // (palette and OAM are 2 KB: a 4 KB page holds them twice, and the second half of the page is past the end. Their pages are
    // the slow path instead: see the I/O below)
    for (u32 a = 0x05000000; a < 0x06000000; a += 0x1000) pt[a >> 12] = nullptr;
    for (u32 a = 0x07000000; a < 0x08000000; a += 0x1000) pt[a >> 12] = nullptr;
    vram_pages9(d);
    if (d.dsi) dsi_map(d, d.c9);
    for (u32 a = 0xffff0000; a != 0; a += 0x1000) pt[a >> 12] = d.bios9 + (a & 0x7fff);
    // the TCMs over everything else
    if (d.c9.cp15_ctrl & (1u << 18)) {
        const u32 size = std::max<u32>(d.c9.itcm_size, 0x1000);
        for (u32 a = 0; a < size && a < 0x02000000; a += 0x1000) pt[a >> 12] = d.itcm + (a & 0x7fff);
    }
    for (u32 p = 0; p < (1u << 20); p++) px[p] = pt[p];
    if (d.c9.cp15_ctrl & (1u << 16)) {
        const u32 size = std::max<u32>(d.c9.dtcm_size, 0x1000);
        for (u32 a = 0; a < size; a += 0x1000) pt[(d.c9.dtcm_base + a) >> 12] = d.dtcm + (a & 0x3fff);
        // (code isn't fetched from the DTCM: px keeps what is under it)
    }
    // ---- ARM7
    pt = d.c7.pt;
    px = d.c7.ptx;
    for (u32 p = 0; p < (1u << 20); p++) pt[p] = nullptr;
    for (u32 a = 0; a < 0x4000; a += 0x1000) pt[a >> 12] = d.bios7 + a;
    for (u32 a = 0x02000000; a < 0x03000000; a += 0x1000) pt[a >> 12] = d.main_ram + (a & d.ram_mask);
    for (u32 a = 0x03000000; a < 0x03800000; a += 0x1000) {
        switch (d.wramcnt & 3) {
        case 0: pt[a >> 12] = d.wram7 + (a & 0xffff); break;
        case 1: pt[a >> 12] = d.swram + (a & 0x3fff); break;
        case 2: pt[a >> 12] = d.swram + 0x4000 + (a & 0x3fff); break;
        default: pt[a >> 12] = d.swram + (a & 0x7fff); break;
        }
    }
    for (u32 a = 0x03800000; a < 0x04000000; a += 0x1000) pt[a >> 12] = d.wram7 + (a & 0xffff);
    vram_pages7(d);
    if (d.dsi) dsi_map(d, d.c7);
    for (u32 p = 0; p < (1u << 20); p++) px[p] = pt[p];
#ifdef DS_JIT
    jit_mapped(d, false);
#endif
    if (d.cap_bank >= 0) take_lent(d);
}

// ---------------------------------------------------------------- I/O
static void told(Ds &d, const char *what, Cpu &c, u32 a, u32 v) {
    static std::vector<u32> seen;  // each register once
    const u32 key = (a & 0x0fffffff) | (c.arm9 ? 0x80000000u : 0) | (what[0] == 'w' ? 0x40000000u : 0);
    if (std::find(seen.begin(), seen.end(), key) != seen.end()) return;
    seen.push_back(key);
    if (d.unknown_io_told++ < 200) log("[io] ARM%d %s %08x (%08x) at pc %08x\n", c.arm9 ? 9 : 7, what, a, v, c.last_pc);
}

static void update_fifo_irqs(Ds &d) {
    // send FIFO empty (bit 2), receive not empty (bit 10)
    if ((d.fifocnt9 & 0x0004) && d.f9to7.n == 0) raise_irq(d.c9, 17);
    if ((d.fifocnt9 & 0x0400) && d.f7to9.n) raise_irq(d.c9, 18);
    if ((d.fifocnt7 & 0x0004) && d.f7to9.n == 0) raise_irq(d.c7, 17);
    if ((d.fifocnt7 & 0x0400) && d.f9to7.n) raise_irq(d.c7, 18);
}

static u16 fifocnt_read(Ds &d, bool arm9) {
    const Fifo &snd = arm9 ? d.f9to7 : d.f7to9, &rcv = arm9 ? d.f7to9 : d.f9to7;
    u16 v = (arm9 ? d.fifocnt9 : d.fifocnt7) & 0xc40c;  // send-empty irq, error, receive irq, enable
    if (snd.n == 0) v |= 1;
    if (snd.n == 16) v |= 2;
    if (rcv.n == 0) v |= 0x100;
    if (rcv.n == 16) v |= 0x200;
    return v;
}

static void fifocnt_write(Ds &d, bool arm9, u16 v) {
    u16 &cnt = arm9 ? d.fifocnt9 : d.fifocnt7;
    Fifo &snd = arm9 ? d.f9to7 : d.f7to9;
    if (v & 8) snd.clear();
    if (v & 0x4000) cnt &= ~0x4000;  // the error acknowledged
    cnt = (cnt & 0x4000) | (v & 0x8404);
    update_fifo_irqs(d);
}

static u32 fifo_receive(Ds &d, Cpu &c) {
    const bool arm9 = c.arm9;
    Fifo &rcv = arm9 ? d.f7to9 : d.f9to7;
    u16 &cnt = arm9 ? d.fifocnt9 : d.fifocnt7;
    u32 &last = arm9 ? d.fifo_last9 : d.fifo_last7;
    if (!(cnt & 0x8000)) return rcv.peek();
    if (!rcv.n) {
        cnt |= 0x4000;
        return last;
    }
    last = rcv.pop();
    if (rcv.n == 0) {
        Cpu &other = arm9 ? d.c7 : d.c9;
        if ((arm9 ? d.fifocnt7 : d.fifocnt9) & 4) raise_irq(other, 17);
    }
    return last;
}

static void fifo_send(Ds &d, Cpu &c, u32 v) {
    u16 &cnt = c.arm9 ? d.fifocnt9 : d.fifocnt7;
    if (!(cnt & 0x8000)) return;
    Fifo &snd = c.arm9 ? d.f9to7 : d.f7to9;
#ifdef DS_IPCLOG
    log("[fifo] frame %d ARM%d sends %08x: tag %x, %x\n", (int)d.frame, c.arm9 ? 9 : 7, v, v & 31, v >> 6);
#endif
    const bool was_empty = snd.n == 0;
    if (!snd.push(v)) {
        cnt |= 0x4000;
        return;
    }
    if (was_empty) {
        Cpu &other = c.arm9 ? d.c7 : d.c9;
        if ((c.arm9 ? d.fifocnt7 : d.fifocnt9) & 0x400) raise_irq(other, 18);
    }
}

static void div_run(Ds &d) {
    const int mode = d.divcnt & 3;
    s64 n = d.div_numer, m = d.div_denom;
    if (mode == 0) n = (s32)n, m = (s32)m;
    else if (mode == 1) m = (s32)m;
    d.divcnt &= ~0x4000;
    if (m == 0) d.divcnt |= 0x4000;
    if (mode == 0) {
        if (m == 0) {
            d.div_result = (s32)n < 0 ? (s64)0xffffffff00000001ull : 0xffffffffll;  // (+-1, the top half the other way)
            d.div_rem = (s32)n;
        } else if ((s32)n == INT32_MIN && m == -1) {
            d.div_result = 0x80000000ll;
            d.div_rem = 0;
        } else {
            d.div_result = (s32)n / (s32)m;
            d.div_rem = (s32)n % (s32)m;
        }
    } else {
        if (m == 0) {
            d.div_result = n < 0 ? 1 : -1;
            d.div_rem = n;
        } else if (n == INT64_MIN && m == -1) {
            d.div_result = INT64_MIN;
            d.div_rem = 0;
        } else {
            d.div_result = n / m;
            d.div_rem = n % m;
        }
    }
}

static void sqrt_run(Ds &d) {
    u64 v = d.sqrt_param;
    if (!(d.sqrtcnt & 1)) v &= 0xffffffff;
    // (the processor's own, at most one off for the largest: put right)
    u64 r = std::min<u64>((u64)__builtin_sqrt((double)v), 0xffffffff);
    while (r * r > v) r--;
    while (r < 0xffffffff && (r + 1) * (r + 1) <= v) r++;
    d.sqrt_result = (u32)r;
}

static u16 io_read16(Cpu &c, u32 a) {
    Ds &d = *c.ds;
    const u32 o = a & 0xffffff;
    if (a >= 0x04100000) {
        if (o == 0x100000 || o == 0x100002) return (u16)(fifo_receive(d, c) >> (o & 2 ? 16 : 0));
        if (o == 0x100010 || o == 0x100012) return (u16)cart_read_data(d, c);
        if (!c.arm9 && a >= 0x04800000) return wifi_read(d, a);
        return 0;
    }
    switch (o) {
    case 0x004: {
        const int s = c.arm9 ? 0 : 1;
        u16 v = d.dispstat[s] & 0xff38;
        if (d.vcount >= 192 && d.vcount < 262) v |= 1;
        // (hblank: the second half of the line's time, roughly; tracked by ds.cpp)
        if (d.dispstat[s] & 2) v |= 2;
        const u32 lyc = (d.dispstat[s] >> 8) | ((d.dispstat[s] & 0x80) << 1);
        if (d.vcount == lyc) v |= 4;
        return v;
    }
    case 0x006: return d.vcount;
    case 0x130: return d.keyinput;
    case 0x136: return c.arm9 ? 0 : (u16)((d.extkeyin & ~0x40) | (d.touching || (d.dsi && !d.dsi->tsc_old) ? 0 : 0x40));
    case 0x138: return c.arm9 ? 0 : d.rtc;
    case 0x180: return c.arm9 ? d.ipcsync9 : d.ipcsync7;
    case 0x184: return fifocnt_read(d, c.arm9);
    case 0x1a0: return d.auxspicnt;
    case 0x1a2: return d.auxspidata;
    case 0x1a4: return (u16)d.romctrl;
    case 0x1a6: return (u16)(d.romctrl >> 16);
    case 0x1c0: return c.arm9 ? 0 : d.spicnt;
    case 0x1c2: return c.arm9 ? 0 : d.spidata;
    case 0x204: return d.exmemcnt;
    case 0x208: return (u16)c.ime;
    case 0x20a: return 0;
    case 0x134: return c.arm9 ? 0 : 0x8000;  // RCNT
    case 0x210: return (u16)c.ie;
    case 0x212: return (u16)((c.ie & ~(d.dsi && !c.arm9 ? IE2_BIT : 0)) >> 16);
    case 0x214: return (u16)c.iflags;
    case 0x216: return (u16)((c.iflags & ~(d.dsi && !c.arm9 ? IE2_BIT : 0)) >> 16);
    case 0x240:
        if (!c.arm9) {  // VRAMSTAT and WRAMSTAT
            u16 v = 0;
            if ((d.vramcnt[2] & 0x87) == 0x82) v |= 1;
            if ((d.vramcnt[3] & 0x87) == 0x82) v |= 2;
            return v | (u16)(d.wramcnt << 8);
        }
        return d.vramcnt[0] | d.vramcnt[1] << 8;
    case 0x242: return d.vramcnt[2] | d.vramcnt[3] << 8;
    case 0x244: return d.vramcnt[4] | d.vramcnt[5] << 8;
    case 0x246: return d.vramcnt[6] | d.wramcnt << 8;
    case 0x248: return d.vramcnt[8] | d.vramcnt[9] << 8;
    case 0x280: return d.divcnt;
    case 0x2b0: return d.sqrtcnt;
    case 0x300: return c.arm9 ? d.postflg9 : d.postflg7;
    case 0x304: return c.arm9 ? d.powcnt1 : d.powcnt2;
    }
    if (o >= 0xb0 && o < 0xe0) {
        Dma &m = (c.arm9 ? d.dma9 : d.dma7)[(o - 0xb0) / 12];
        const u32 r = (o - 0xb0) % 12;
        if (r == 8) return (u16)m.cnt;
        if (r == 10) return (u16)(m.cnt >> 16);
        return 0;
    }
    if (c.arm9 && o >= 0xe0 && o < 0xf0) return (u16)(d.dma9[(o - 0xe0) / 4].fill >> ((o & 2) * 8));
    if (o >= 0x100 && o < 0x110) {
        const int i = (o - 0x100) / 4;
        if (o & 2) return (c.arm9 ? d.tm9 : d.tm7)[i].ctrl;
        return timer_read(c, i);
    }
    if (c.arm9) {
        if (o >= 0x2a0 && o < 0x2b0) {
            if (d.div_due) d.div_due = false, div_run(d);
            const u64 v = o < 0x2a8 ? (u64)d.div_result : (u64)d.div_rem;
            return (u16)(v >> ((o & 6) * 8));
        }
        if (o >= 0x290 && o < 0x2a0) {
            const u64 v = o < 0x298 ? (u64)d.div_numer : (u64)d.div_denom;
            return (u16)(v >> ((o & 6) * 8));
        }
        if (d.sqrt_due && (o == 0x2b4 || o == 0x2b6)) d.sqrt_due = false, sqrt_run(d);
        if (o == 0x2b4 || o == 0x2b6) return (u16)(d.sqrt_result >> ((o & 2) * 8));
        if (o >= 0x2b8 && o < 0x2c0) return (u16)(d.sqrt_param >> ((o & 6) * 8));
        if (o >= 0x320 && o < 0x700) return (u16)gpu3d_read(d, a, 2);
        if (o < 0x70 || (o >= 0x1000 && o < 0x1070)) {
            u16 v;
            memcpy(&v, d.io9 + o, 2);
            return v;
        }
    } else {
        if (o >= 0x400 && o < 0x520) {
            u16 v;
            memcpy(&v, d.io7 + o, 2);
            return v;
        }
        if (o == 0x206 || o == 0x301) return 0;
    }
    if (d.dsi && ((o >= 0x4000 && o < 0x5000) || (o >= 0x218 && o < 0x220))) return dsi_read16(c, a);
    told(d, "read", c, a, 0);
    return 0;
}

static void io_write16(Cpu &c, u32 a, u16 v, u16 mask) {
    Ds &d = *c.ds;
    const u32 o = a & 0xffffff;
    if (a >= 0x04100000) {
        if (!c.arm9 && a >= 0x04800000) wifi_write(d, a, v, mask);
        return;
    }
    auto merge = [&](u16 old) { return (u16)((old & ~mask) | (v & mask)); };
    switch (o) {
    case 0x004: {
        const int s = c.arm9 ? 0 : 1;
        d.dispstat[s] = (d.dispstat[s] & 0x0007) | (merge(d.dispstat[s]) & 0xffb8);
        return;
    }
    case 0x006: return;
    case 0x130: return;
    case 0x132: return;
    case 0x138:
        if (!c.arm9) rtc_write(d, merge(d.rtc));
        return;
    case 0x180: {
#ifdef DS_IPCLOG
        log("[ipc] line %d ARM%d writes %04x (has %04x) pc %08x r5 %x\n", d.vcount, c.arm9 ? 9 : 7, v, c.arm9 ? d.ipcsync9 : d.ipcsync7, c.last_pc, c.r[5]);
#endif
        u16 &mine = c.arm9 ? d.ipcsync9 : d.ipcsync7;
        u16 &theirs = c.arm9 ? d.ipcsync7 : d.ipcsync9;
        const u16 nv = merge(mine);
        mine = (mine & 0x000f) | (nv & 0x4f00);
        theirs = (theirs & 0x6f00) | ((nv >> 8) & 0xf);
        if ((nv & 0x2000) && (theirs & 0x4000)) raise_irq(c.arm9 ? d.c7 : d.c9, 16);
        return;
    }
    case 0x184: fifocnt_write(d, c.arm9, merge(fifocnt_read(d, c.arm9))); return;
    case 0x1a0:
        d.auxspicnt = merge(d.auxspicnt);
        return;
    case 0x1a2:
        if (mask & 0xff) cart_spi_write(d, (u8)v);
        return;
    case 0x1a4:
        cart_write_romctrl(d, c, (d.romctrl & 0xffff0000) | merge((u16)d.romctrl));
        return;
    case 0x1a6:
        cart_write_romctrl(d, c, (d.romctrl & 0xffff) | (u32)merge((u16)(d.romctrl >> 16)) << 16);
        return;
    case 0x1a8: case 0x1aa: case 0x1ac: case 0x1ae: {
        const int i = o - 0x1a8;
        if (mask & 0xff) d.romcmd[i] = (u8)v;
        if (mask & 0xff00) d.romcmd[i + 1] = (u8)(v >> 8);
        return;
    }
    case 0x1c0:
        if (!c.arm9) d.spicnt = (d.spicnt & 0x0080) | (merge(d.spicnt) & 0xcf03);
        if (!c.arm9 && !(d.spicnt & 0x8000)) d.spi_dev_step = 0;
        return;
    case 0x1c2:
        if (!c.arm9 && (mask & 0xff)) spi_write(d, (u8)v);
        return;
    case 0x204:
        if (c.arm9) d.exmemcnt = (d.exmemcnt & 0x007f) | (merge(d.exmemcnt) & 0xff80) | (merge(d.exmemcnt) & 0x7f);
        else d.exmemcnt = (d.exmemcnt & 0xff80) | (merge(d.exmemcnt) & 0x7f);
        return;
    case 0x206: return;
    case 0x208: c.ime = merge((u16)c.ime) & 1; return;
    case 0x20a: return;
    case 0x134: return;
    case 0x210: c.ie = (c.ie & 0xffff0000) | merge((u16)c.ie); return;
    case 0x212:
        c.ie = (c.ie & 0xffff) | (u32)merge((u16)(c.ie >> 16)) << 16;
        if (d.dsi && !c.arm9) dsi_irq_written(d);
        return;
    case 0x214: c.iflags &= ~(u32)(v & mask); return;
    case 0x216:
        c.iflags &= ~((u32)(v & mask) << 16);
        if (c.arm9 && (v & mask & 0x20)) gpu3d_fifo_irq(d);  // (still less than half full: on again)
        if (d.dsi && !c.arm9) dsi_irq_written(d);
        return;
    case 0x240: case 0x242: case 0x244: case 0x246: case 0x248: {
        if (!c.arm9) return;
        bool wram_changed = false, vram_changed = false;
        for (int k = 0; k < 2; k++) {
            if (!(mask >> (8 * k) & 0xff)) continue;
            const u32 r = o - 0x240 + k;
            const u8 b = (u8)(v >> (8 * k));
            if (r == 7) {
                if (d.wramcnt != (b & 3)) d.wramcnt = b & 3, wram_changed = true;
            } else if (d.vramcnt[r] != b) {
                d.vramcnt[r] = b, vram_changed = true;
                vram_stamp(d, r < 7 ? (int)r : (int)r - 1);
            }
        }
        if (wram_changed) map_memory(d);
        else if (vram_changed) remap_vram(d);
        return;
    }
    case 0x280: d.divcnt = merge(d.divcnt) & 3; d.div_due = true; return;
    case 0x2b0: d.sqrtcnt = merge(d.sqrtcnt) & 1; d.sqrt_due = true; return;
    case 0x300:
        if (c.arm9) d.postflg9 = (d.postflg9 & 1) | (v & 3);
        else d.postflg7 |= v & 1;
        if (!c.arm9 && (mask & 0xff00) && (v >> 8) == 0x80) c.halted = true;  // HALTCNT
        return;
    case 0x304:
#ifdef DS_POWLOG
        if (c.arm9 && d.frame >= DS_POWLOG && d.frame < DS_POWLOG + 14) log("[pow] frame %d line %d: %04x pc %08x\n", (int)d.frame, d.vcount, v, c.last_pc);
#endif
        if (c.arm9) d.powcnt1 = merge(d.powcnt1) & 0x820f;
        else d.powcnt2 = merge(d.powcnt2) & 3;
        return;
    case 0x308: return;
    }
    if (o >= 0xb0 && o < 0xe0) {
        const int ch = (o - 0xb0) / 12;
        Dma &m = (c.arm9 ? d.dma9 : d.dma7)[ch];
        const u32 r = (o - 0xb0) % 12;
        auto set16 = [&](u32 &w, int hi) { w = (w & ~(0xffffu << (16 * hi))) | ((u32)merge((u16)(w >> (16 * hi))) << (16 * hi)); };
        if (r < 4) set16(m.src, r >> 1);
        else if (r < 8) set16(m.dst, (r - 4) >> 1);
        else {
            set16(m.cnt, (r - 8) >> 1);
            if (r == 10) dma_write_cnt(c, ch);
        }
        return;
    }
    if (c.arm9 && o >= 0xe0 && o < 0xf0) {
        u32 &f = d.dma9[(o - 0xe0) / 4].fill;
        const int sh = (o & 2) * 8;
        f = (f & ~(0xffffu << sh)) | ((u32)merge((u16)(f >> sh)) << sh);
        return;
    }
    if (o >= 0x100 && o < 0x110) {
        const int i = (o - 0x100) / 4;
        Timer &t = (c.arm9 ? d.tm9 : d.tm7)[i];
        if (o & 2) timer_write(c, i, merge(t.ctrl));
        else timers_catch_up(c), t.reload = merge(t.reload);
        return;
    }
    if (c.arm9) {
        if (o >= 0x290 && o < 0x2a0) {
            s64 &w = o < 0x298 ? d.div_numer : d.div_denom;
            const int sh = (o & 6) * 8;
            const u64 m64 = (u64)mask << sh;
            w = (s64)(((u64)w & ~m64) | (((u64)v << sh) & m64));
            d.div_due = true;
            return;
        }
        if (o >= 0x2b8 && o < 0x2c0) {
            const int sh = (o & 6) * 8;
            const u64 m64 = (u64)mask << sh;
            d.sqrt_param = (d.sqrt_param & ~m64) | (((u64)v << sh) & m64);
            d.sqrt_due = true;
            return;
        }
        if (o >= 0x320 && o < 0x700) {
            gpu3d_write(d, a, v, 2);
            return;
        }
        if (o < 0x70 || (o >= 0x1000 && o < 0x1070)) {
            u16 old;
            memcpy(&old, d.io9 + o, 2);
            old = merge(old);
            memcpy(d.io9 + o, &old, 2);
            return;
        }
    } else {
        if (o >= 0x400 && o < 0x520) {
            u16 old;
            memcpy(&old, d.io7 + o, 2);
            old = merge(old);
            memcpy(d.io7 + o, &old, 2);
            spu_write(d, o, old, 2);
            return;
        }
    }
    if (d.dsi && ((o >= 0x4000 && o < 0x5000) || (o >= 0x218 && o < 0x220))) return dsi_write16(c, a, v, mask);
    told(d, "write", c, a, v);
}

// palette and OAM: 2 KB each, through the slow path (see map_memory)
static u8 *pal_oam(Ds &d, u32 a) {
    if ((a >> 24) == 5) return d.palette + (a & 0x7ff);
    return d.oam + (a & 0x7ff);
}

static bool unmapped_read(Cpu &c, u32 a) {
    const u32 r = a >> 24;
    if (c.arm9 && (r == 5 || r == 7)) return false;
    if (r == 4) return false;
    return true;
}

#ifdef DS_JITCHECK
extern u64 jit_io_touch;
#define JIT_TOUCH jit_io_touch++
#else
#define JIT_TOUCH (void)0
#endif
// a write the fast path left: to a page translated code came from, which is plain memory (jit.cpp)
#ifdef DS_JIT
#define JIT_CODE_WRITE(n) \
    if (u8 *jp = c.pt[a >> 12]) { \
        if (!memcmp(jp + (a & 0xfff), &v, n)) return; /* (what is there already: a game that writes the same instruction again and again) */ \
        jit_write(c, a, n); \
        memcpy(jp + (a & 0xfff), &v, n); \
        return; \
    }
#else
#define JIT_CODE_WRITE(n)
#endif
#ifdef DS_PROF
u64 io_calls[2];
#define IOC(w) (io_calls[w]++, JIT_TOUCH)
#else
#define IOC(w) JIT_TOUCH
#endif
// VRAM reached the slow way: a bank that is away (vram_lend) is waited for, and then read or written as ever
#define VRAM_BACK(again) \
    if ((a >> 24) == 6 && c.ds->cap_bank >= 0 && vram_wait(*c.ds) && c.pt[a >> 12]) again
u8 rd8_io(Cpu &c, u32 a) {
    VRAM_BACK(return c.pt[a >> 12][a & 0xfff]);
    IOC(0);
    if (c.arm9 && ((a >> 24) == 5 || (a >> 24) == 7)) return *pal_oam(*c.ds, a);
    if (unmapped_read(c, a)) return 0;
    const u16 v = io_read16(c, a & ~1u);
    return (u8)(v >> ((a & 1) * 8));
}
u16 rd16_io(Cpu &c, u32 a) {
    VRAM_BACK(return rd16(c, a));
    IOC(0);
    if (c.arm9 && ((a >> 24) == 5 || (a >> 24) == 7)) {
        u16 v;
        memcpy(&v, pal_oam(*c.ds, a), 2);
        return v;
    }
    if (unmapped_read(c, a)) return 0;
    return io_read16(c, a);
}
// the divider's and the square root's numbers and results, a word at a time as the games have them
static u32 math_read32(Ds &d, u32 o) {
    if (o < 0x2a0) return (u32)((u64)(o < 0x298 ? d.div_numer : d.div_denom) >> (o & 4) * 8);
    if (o < 0x2b0) {
        if (d.div_due) d.div_due = false, div_run(d);
        return (u32)((u64)(o < 0x2a8 ? d.div_result : d.div_rem) >> (o & 4) * 8);
    }
    if (o >= 0x2b8) return (u32)(d.sqrt_param >> (o & 4) * 8);
    if (o < 0x2b4) return d.sqrtcnt;
    if (d.sqrt_due) d.sqrt_due = false, sqrt_run(d);
    return d.sqrt_result;
}
static bool math_write32(Ds &d, u32 o, u32 v) {
    const u32 sh = (o & 4) * 8;
    const u64 m = 0xffffffffull << sh;
    if (o < 0x2a0) {
        s64 &w = o < 0x298 ? d.div_numer : d.div_denom;
        w = (s64)(((u64)w & ~m) | (u64)v << sh), d.div_due = true;
        return true;
    }
    if (o < 0x2b8) return false;
    d.sqrt_param = (d.sqrt_param & ~m) | (u64)v << sh, d.sqrt_due = true;
    return true;
}
u32 rd32_io(Cpu &c, u32 a) {
    VRAM_BACK(return rd32(c, a));
    IOC(0);
    Ds &d = *c.ds;
    if (c.arm9 && ((a >> 24) == 5 || (a >> 24) == 7)) {
        u32 v;
        memcpy(&v, pal_oam(d, a), 4);
        return v;
    }
    if (unmapped_read(c, a)) return 0;
    const u32 o = a & 0xffffff;
    if (a == 0x04100000) return fifo_receive(d, c);
    if (a == 0x04100010) return cart_read_data(d, c);
    if (c.arm9 && o >= 0x320 && o < 0x700) return gpu3d_read(d, a, 4);
    if (c.arm9 && o >= 0x290 && o < 0x2c0) return math_read32(d, o);
    if (d.dsi && o >= 0x4000 && o < 0x5000) return dsi_read32(c, a);
    return io_read16(c, a) | (u32)io_read16(c, a + 2) << 16;
}
void wr8_io(Cpu &c, u32 a, u8 v) {
    VRAM_BACK({ c.pt[a >> 12][a & 0xfff] = v; return; });
    JIT_CODE_WRITE(1);
    IOC(1);
    if (c.arm9 && ((a >> 24) == 5 || (a >> 24) == 7)) return;  // (8-bit writes to palette and OAM are ignored)
    if ((a >> 24) != 4) return;
    if (c.arm9 && (a & 0xffffff) >= 0x320 && (a & 0xffffff) < 0x700) {
        gpu3d_write(*c.ds, a, v, 1);
        return;
    }
    const u32 sh = (a & 1) * 8;
    io_write16(c, a & ~1u, (u16)(v << sh), (u16)(0xff << sh));
}
void wr16_io(Cpu &c, u32 a, u16 v) {
    VRAM_BACK({ memcpy(c.pt[a >> 12] + (a & 0xffe), &v, 2); return; });
    JIT_CODE_WRITE(2);
    IOC(1);
    if (c.arm9 && ((a >> 24) == 5 || (a >> 24) == 7)) {
        memcpy(pal_oam(*c.ds, a), &v, 2);
        return;
    }
    if ((a >> 24) != 4) return;
    io_write16(c, a, v, 0xffff);
}
void wr32_io(Cpu &c, u32 a, u32 v) {
    VRAM_BACK({ memcpy(c.pt[a >> 12] + (a & 0xffc), &v, 4); return; });
    JIT_CODE_WRITE(4);
    IOC(1);
    Ds &d = *c.ds;
    if (c.arm9 && ((a >> 24) == 5 || (a >> 24) == 7)) {
        memcpy(pal_oam(d, a), &v, 4);
        return;
    }
    if ((a >> 24) != 4) return;
    const u32 o = a & 0xffffff;
    if (o == 0x188) {
        fifo_send(d, c, v);
        return;
    }
    if (o == 0x100010) return;
    if (c.arm9 && o >= 0x320 && o < 0x700) {
        gpu3d_write(d, a, v, 4);
        return;
    }
    if (c.arm9 && o >= 0x290 && o < 0x2c0 && math_write32(d, o, v)) return;
    if (o == 0x1a4) {
        cart_write_romctrl(d, c, v);
        return;
    }
    if (d.dsi && o >= 0x4000 && o < 0x5000 && dsi_write32(c, a, v)) return;
    io_write16(c, a, (u16)v, 0xffff);
    io_write16(c, a + 2, (u16)(v >> 16), 0xffff);
}

}  // namespace ds
