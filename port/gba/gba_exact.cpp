// The Advance as it is, a cycle of the bus at a time (gba_exact.h): the cartridge and its prefetch, and the order things happen in. The
// processor's own step is in gba_arm.cpp, with its instructions.
#include "gba_exact.h"

#include <algorithm>

namespace gbx {

// ---------------------------------------------------------------- the cartridge: a fetch that isn't what was read ahead
u32 x_rom_fetch_far(Gba &g, u32 a, bool thumb) {
    GbaExact &x = g.x;
    const u32 r = a >> 24, size = thumb ? 2 : 4;
    if (!x.prefetch) {
        const u32 first = x.seq && (a & 0x1ffff) ? x.s16[r] : x.n16[r];
        return thumb ? first : first + x.s16[r];
    }
    const u64 now = gba_now(g);
    const u32 cost = (x.seq && !x.pf_on && (a & 0x1ffff) ? x.s16[r] : x.n16[r]) + (thumb ? 0 : x.s16[r]);
    x.pf_on = true, x.pf_head = a + size, x.pf_count = 0, x.pf_at = now + cost;
    return cost;
}
static u32 stop_ahead(Gba &g) {  // the cartridge is wanted for something else: a halfword in its last cycle is waited for
    GbaExact &x = g.x;
    if (!x.pf_on) return 0;
    x.pf_on = false, x.busy = true;
    if (g.s.c.r[15] - 0x08000000 >= 0x06000000) return 0;
    const u64 now = gba_now(g);
    ahead_to(x, now);
    return x.pf_count < 8 && x.pf_at + half(x, x.pf_head + 2 * x.pf_count) == now + 1;
}
u32 x_rom_data(Gba &g, u32 a, u32 size) {
    GbaExact &x = g.x;
    const u32 r = a >> 24, late = stop_ahead(g);
    if (r >= 14) return late + x.n16[14];  // (the save's memory gives a byte, whatever is asked)
    const u32 first = x.data_seq && (a & 0x1ffff) ? x.s16[r] : x.n16[r];
    return late + first + (size == 4 ? x.s16[r] : 0);
}

// ---------------------------------------------------------------- DMA
// one channel's cycles: the first of each side in no order, the rest in order, and two (four from the cartridge to itself) to begin
u64 x_dma_cost(Gba &g, u32 src, u32 dst, u32 count, bool word) {
    GbaExact &x = g.x;
    const u32 rs = src >> 24, rd = dst >> 24;
    auto cart = [](u32 r) { return r - 8 < 8; };
    u64 n = cart(rs) && cart(rd) ? 4 : 2;
    if (cart(rs) || cart(rd)) n += stop_ahead(g);
    for (const u32 r : {rs, rd}) {
        if (r >= 16) n += count;
        else n += word ? x.n32[r] + (u64)(count - 1) * x.s32[r] : x.n16[r] + (u64)(count - 1) * x.s16[r];
    }
    x.seq = false;
    return n;
}

// ---------------------------------------------------------------- waits, and the way in and out
void x_costs(Gba &g) {
    GbaExact &x = g.x;
    static const u8 first[4] = {4, 3, 2, 8}, second[3][2] = {{2, 1}, {4, 1}, {8, 1}};
    static const u8 d32[8] = {1, 1, 6, 1, 1, 2, 2, 1};
    const u16 w = ld<u16>(g.s.io + 0x204);
    for (u32 r = 0; r < 8; r++) x.n16[r] = x.s16[r] = r == 2 ? 3 : 1, x.n32[r] = x.s32[r] = d32[r];
    for (u32 r = 8; r < 14; r++) {
        const u32 k = (r - 8) / 2;
        x.n16[r] = 1 + first[w >> (2 + 3 * k) & 3], x.s16[r] = 1 + second[k][w >> (4 + 3 * k) & 1];
        x.n32[r] = x.n16[r] + x.s16[r], x.s32[r] = 2 * x.s16[r];
    }
    for (u32 r = 14; r < 16; r++) x.n16[r] = x.s16[r] = x.n32[r] = x.s32[r] = 1 + first[w & 3];
    const bool was = x.prefetch;
    x.prefetch = w >> 14 & 1;
    if (was != x.prefetch) x.pf_on = false;
}

void gba_exact(Gba &g, bool on) {
    if (g.exact == on) return;
    g.exact = on;
    if (on) {
        g.x = {};
        g.x.flush = true;
        x_costs(g);
        g.x.line = g.s.ime && (g.s.ie & g.s.iflag);
        for (u64 &t : g.x.dma_at) t = ~0ull;
    } else {
        for (int n = 0; n < 4; n++)  // (one about to begin does now)
            if (g.x.dma_at[n] != ~0ull) g.x.dma_at[n] = ~0ull, gba_dma_now(g, n);
        gba_resched(g);
    }
    gba_map(g);
    rec_gba_forget(g);
    g.s.c.leave = 1;
}

void x_events(Gba &g) { g.x.frame |= gba_events(g); }

}  // namespace gbx
