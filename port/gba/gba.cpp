// The Advance as a whole: starting, a frame at a time, the buttons, interrupts.
#include "gba.h"
#include "wide.h"
#include "cable.h"

#include <stdlib.h>

#include <algorithm>

namespace gbx {

void gba_init(Gba &g, const u8 *rom, u32 size, u16 rom_waits) {
    arm_tables();
    if ((uintptr_t)rom & k_tag) log("[gba] the image must be at a multiple of 1024\n"), abort();
    memset(&g.s, 0, sizeof g.s);
    g.rom = rom, g.rom_size = size, g.rom_waits = rom_waits;
    if (!g.rdp) g.rdp = (u64 *)calloc(k_pages, 8), g.wrp = (u64 *)calloc(k_pages, 8);  // (32 MB each: the system gives only the part used)
    cart_detect(g);
    ppu_colours(g, 0);
    gba_reset(g);
}

void gba_reset(Gba &g) {
    GbaState &s = g.s;
    const std::vector<u8> save(s.save, s.save + sizeof s.save);
    const u32 kind = s.save_kind, bits = s.ee_addr_bits;
    memset(&s, 0, sizeof s);
    memcpy(s.save, save.data(), save.size());
    const bool exact = g.exact;
    g.exact = false;
    s.save_kind = kind, s.ee_addr_bits = bits;
    bios_init(g);
    ArmCpu &c = s.c;
    c.cpsr = M_SYS;
    c.r[13] = 0x03007f00, c.r[14] = 0x08000000, c.r[15] = 0x08000000;
    c.bank13[2] = 0x03007fa0, c.bank13[3] = 0x03007fe0;
    st<u16>(s.io, 0x80);
    st<u16>(s.io + 0x20, 0x100), st<u16>(s.io + 0x26, 0x100), st<u16>(s.io + 0x30, 0x100), st<u16>(s.io + 0x36, 0x100);
    st<u16>(s.io + 0x88, 0x200), st<u16>(s.io + 0x134, 0x8000), s.io[0x300] = 1;
    sound_reset(g);
    gba_map(g);
    rec_gba_forget(g);
    g.ahead_pc = ~0u;
    gba_resched(g);
    s.c.leave = 0;
    gba_exact(g, exact);
}

void gba_mapped(Gba &g) {
    gba_map(g);
    rec_gba_forget(g);
    g.ahead_pc = ~0u;
    g.blip.reset(16777216.0, gba_now(g));
    memset(g.s.psg.out, 0, sizeof g.s.psg.out), memset(g.s.fifo_out, 0, sizeof g.s.fifo_out);
    g.s.psg.mix(g.blip);
}

void gba_check_irq(Gba &g) {
    if (gba_irq_due(g)) g.s.c.leave = 1;
    if (!g.exact) return;
    const bool line = g.s.ime && (g.s.ie & g.s.iflag);
    if (line && !g.x.line) g.x.irq_at = (g.x.event ? g.x.event : gba_now(g)) + 3;
    g.x.line = line;
}
void gba_irq(Gba &g, u32 flag) {
    g.s.iflag |= (u16)flag;
    gba_check_irq(g);
}

void gba_keys(Gba &g, u32 k) {
    if ((k & (K_LEFT | K_RIGHT)) == (K_LEFT | K_RIGHT)) k &= ~(K_LEFT | K_RIGHT);
    if ((k & (K_UP | K_DOWN)) == (K_UP | K_DOWN)) k &= ~(K_UP | K_DOWN);
    g.s.keys = (u16)(k & 0x3ff);
    const u16 cnt = ld<u16>(g.s.io + 0x132);
    if (!(cnt & 0x4000)) return;
    const u16 want = cnt & 0x3ff;
    if (cnt & 0x8000 ? (g.s.keys & want) == want : (g.s.keys & want) != 0) gba_irq(g, IRQ_KEYPAD);
}

const u32 *gba_picture(const Gba &g) { return g.pic[g.drawing ^ 1][0]; }

bool gba_turn(Gba &g, bool one) {
    ArmCpu &c = g.s.c;
    const bool asleep = c.halted;
    if (c.halted) {
        if (g.s.ie & g.s.iflag) c.halted = 0;
        else c.budget = c.budget < 0 ? c.budget : 0;  // (asleep: straight to the next event)
    }
    if (g.exact) {
        if (!c.halted) {
            if (asleep && g.x.line) c.budget -= std::max<s64>((s64)(g.x.irq_at - gba_now(g)), 0);
            x_run(g);
        }
        bool frame = g.x.frame;
        g.x.frame = false;
        if (c.budget <= 0) frame |= gba_events(g);
        return frame;
    }
    if (!c.halted) {
        if (gba_irq_due(g)) arm_take_irq(g);
        c.leave = 0;
        if (c.budget <= 0) {
        } else if (one) {
            arm_step(g);
        } else if (!rec_gba_run(g)) {
            while (c.budget > 0 && !c.leave) arm_step(g), g.n_interp++;
        }
    }
    const bool frame = c.budget <= 0 && gba_events(g);
    if (g.after && !one) g.after(g);
    return frame;
}

static void frame_over(Gba &g) {
    if (!g.skip_picture) {
        g.drawing ^= 1;
        if (g.wide) g.wide->frame(g, gba_picture(g));
    }
    if (g.save_dirty) g.save_quiet++;
}
void gba_frame(Gba &g) {
    while (!gba_turn(g, false)) {}
    frame_over(g);
}

void gba_run_to(Gba &g, u64 t) {
    g.stop = t, g.stopped = false;
    gba_resched(g);
    while (!g.stopped)
        if (gba_turn(g, false)) frame_over(g);
    g.stop = ~0ull;
}

// what the game sets the cartridge's waits to in its first seconds: the costs of its code are reckoned with it
u16 gba_probe_waits(const u8 *rom, u32 size) {
    Gba *g = new Gba();
    gba_init(*g, rom, size, 0x4317);
    g->skip_picture = true;
    u16 v = 0;
    for (int i = 0; i < 40; i++) {
        gba_frame(*g);
        v = ld<u16>(g->s.io + 0x204);
        if (v & 0x4000) break;
    }
    delete g;
    return v;
}

}  // namespace gbx
