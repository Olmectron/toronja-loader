// "Simulate a real GBA": every access of the bus at its own cost and in its own order, for the few programs that measure the console (and
// for whoever wants it so). Interpreted: the translated code reckons a block's cycles together, which is fast and near, not this.
//
//   - Three instructions are in the processor at once: the one being done, and two already fetched. A program that writes over the next two
//     still runs what was there before.
//   - The cartridge gives halfwords in order fast (S) and any other slowly (N); an access of data, or a cycle spent inside the processor,
//     breaks the order. With WAITCNT's prefetch the cartridge is read ahead, up to eight halfwords, whenever the bus to it is free.
//   - Multiplying takes as long as its number is wide. A timer counts from the second cycle after it is started. A DMA begins two cycles
//     after its cause, and an interrupt is seen three after.
#pragma once
#include "gba.h"

#include <algorithm>

namespace gbx {

void x_events(Gba &g);                       // what was due by now
extern bool x_loops;                         // (off to check that it changes nothing)
u32 x_rom_fetch_far(Gba &g, u32 a, bool thumb);
u32 x_rom_data(Gba &g, u32 a, u32 size);     // and an access of data

// The cartridge, read ahead
static inline u32 half(const GbaExact &x, u32 a) { return a & 0x1ffff ? x.s16[a >> 24 & 15] : x.n16[a >> 24 & 15]; }  // (a burst ends every 128 KB)

// the halfwords that came since it was last looked at
static inline void ahead_to(GbaExact &x, u64 now) {
    while (x.pf_count < 8) {
        const u64 t = x.pf_at + half(x, x.pf_head + 2 * x.pf_count);
        if (t > now) return;
        x.pf_at = t, x.pf_count++;
    }
}
// what a fetch from the cartridge costs now
static inline u32 x_rom_fetch(Gba &g, u32 a, bool thumb) {
    GbaExact &x = g.x;
    const u32 size = thumb ? 2 : 4, need = size / 2;
    const u64 now = gba_now(g);
    if (__builtin_expect(x.pf_on && a == x.pf_head, 1)) {
        ahead_to(x, now);
        x.pf_head += size;
        if (x.pf_count >= need) {
            if (x.pf_count == 8) x.pf_at = now;  // (it was full, and goes on now)
            x.pf_count -= need;
            return 1;
        }
        u64 t = x.pf_at;
        for (u32 i = x.pf_count; i < need; i++) t += half(x, a + 2 * i);
        x.pf_count = 0, x.pf_at = t;
        return (u32)std::max<u64>(t - now, 1);
    }
    return x_rom_fetch_far(g, a, thumb);
}

static inline void x_idle(Gba &g, s32 n) { g.s.c.budget -= n, g.x.seq = false; }

static inline void x_data(Gba &g, u32 a, u32 size) {  // the time of an access, before it is done
    GbaExact &x = g.x;
    const u32 r = a >> 24;
    g.s.c.budget -= r - 8 < 8 ? x_rom_data(g, a, size) : r < 8 ? (size == 4 ? x.n32[r] : x.n16[r]) : 1;
    x.seq = false, x.data_seq = true;
    if (__builtin_expect(g.s.c.budget <= 0, 0)) x_events(g);
}

// The instructions (gba_arm.cpp) and the BIOS's calls (gba_bios.cpp) are written once, for both ways: X, this one.
// (In it the page table's own costs are all 0.)
static inline void x_look(Gba &g, u32 a) {
    // (what only an event changes: the picture's line and state, the buttons, the interrupts)
    if (a >> 24 == 4) g.x.busy |= !((a & 0xffffff) - 4 < 4 || (a & 0xfffffe) == 0x130 || (a & 0xffffff) - 0x200 < 10);
}
template <bool X> static inline u32 rd32(Gba &g, u32 a) {
    if constexpr (X) x_data(g, a & ~3u, 4), x_look(g, a), g.x.loaded = true;
    return gba_rd32(g, a);
}
template <bool X> static inline u32 rd16(Gba &g, u32 a) {
    if constexpr (X) x_data(g, a & ~1u, 2), x_look(g, a), g.x.loaded = true;
    return gba_rd16(g, a);
}
template <bool X> static inline u32 rd8(Gba &g, u32 a) {
    if constexpr (X) x_data(g, a, 1), x_look(g, a), g.x.loaded = true;
    return gba_rd8(g, a);
}
template <bool X> static inline void wr32(Gba &g, u32 a, u32 v) {
    if constexpr (X) x_data(g, a & ~3u, 4), g.x.busy = true;
    gba_wr32(g, a, v);
}
template <bool X> static inline void wr16(Gba &g, u32 a, u32 v) {
    if constexpr (X) x_data(g, a & ~1u, 2), g.x.busy = true;
    gba_wr16(g, a, v);
}
template <bool X> static inline void wr8(Gba &g, u32 a, u32 v) {
    if constexpr (X) x_data(g, a, 1), g.x.busy = true;
    gba_wr8(g, a, v);
}

}  // namespace gbx
