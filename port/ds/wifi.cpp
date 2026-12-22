// The DS's wireless chip, as far as a console with nobody near it needs: its registers and memory answer as the real ones do, so the
// games' driver passes its own test of them at the start and a game that turns the wireless on (some do on their title screen, to look
// for others) goes on instead of waiting for ever. Nothing is sent and nobody is ever heard.
#include "ds.h"

namespace ds {

// the bits that can be written of the registers that don't keep them all
static u16 kept(u32 r) {
    switch (r) {
    case 0x006: return 0x003f;
    case 0x02a: return 0x07ff;
    case 0x056: case 0x05a: return 0x0ffe;
    case 0x058: case 0x062: case 0x068: case 0x074: return 0x1ffe;
    case 0x05c: case 0x064: case 0x06c: case 0x130: return 0x0fff;
    case 0x132: return 0x8fff;
    default: return 0xffff;
    }
}
// the baseband's registers that are read only: their fixed values (-1: not one of them)
static int bb_fixed(u32 r) {
    if (r == 0x00) return 0x6d;
    if (r == 0x5d) return 0x01;
    if (r == 0x64) return 0xff;
    if ((r >= 0x0d && r <= 0x12) || (r >= 0x16 && r <= 0x1a) || r == 0x27 || r == 0x4d || (r >= 0x5e && r <= 0x61) || r == 0x66 || r >= 0x69) return 0;
    return -1;
}

static void wifi_irq(Ds &d, int bit) {
    u16 *io = d.wifi_io;
    const bool was = io[0x010 / 2] & io[0x012 / 2];
    io[0x010 / 2] |= (u16)(1u << bit);
    if (!was && (io[0x010 / 2] & io[0x012 / 2])) raise_irq(d.c7, 24);
}

u16 wifi_read(Ds &d, u32 a) {
    const u32 o = a & 0x7ffe;
    if (o >= 0x4000 && o < 0x6000) return d.wifi_ram[(o & 0x1fff) / 2];
    if (o >= 0x2000) return 0xffff;
    u16 *io = d.wifi_io;
    const u32 r = o & 0xffe;
    switch (r) {
    case 0x000: return 0x1440;  // the chip: a DS's (a Lite's: 0xc340)
    case 0x044: {               // random numbers
        const u16 v = io[r / 2] ? io[r / 2] : 0x3ff;
        io[r / 2] = (u16)(((v & 1) ^ ((v << 1) & 0x7fe)) ^ ((v >> 10) & 1));
        return (u16)(v & 0x7ff);
    }
    case 0x060: {  // the memory read a half-word at a time
        const u32 at = io[0x058 / 2] & 0x1ffe;
        u32 next = at + 2;
        if (next == (u32)(io[0x052 / 2] & 0x1ffe)) next = io[0x050 / 2] & 0x1ffe;
        if (next == (u32)(io[0x05a / 2] & 0x1ffe)) next += io[0x05c / 2] * 2;
        io[0x058 / 2] = (u16)(next & 0x1ffe);
        return d.wifi_ram[at / 2];
    }
    case 0x15e: case 0x180: return 0;  // the serial lines: never busy
    case 0x19c: return 0x0004;         // the radio's pins: nothing received, nothing sent
    case 0x214: return (io[0x03c / 2] & 0x200) ? 0x0000 : 0x0009;
    default: return io[r / 2];
    }
}

void wifi_write(Ds &d, u32 a, u16 v, u16 mask) {
    const u32 o = a & 0x7ffe;
    if (o >= 0x4000 && o < 0x6000) {
        u16 &m = d.wifi_ram[(o & 0x1fff) / 2];
        m = (u16)((m & ~mask) | (v & mask));
        return;
    }
    if (o >= 0x2000) return;
    u16 *io = d.wifi_io;
    const u32 r = o & 0xffe;
    u16 &q = io[r / 2];
    const u16 nv = (u16)((q & ~mask) | (v & mask));
    switch (r) {
    case 0x000: return;
    case 0x010: q &= (u16)~(v & mask); return;  // IF: acknowledged
    case 0x012: {
        const bool was = io[0x010 / 2] & q;
        q = nv;
        if (!was && (io[0x010 / 2] & q)) raise_irq(d.c7, 24);
        return;
    }
    case 0x021c: case 0x21e: {  // IF set by hand, IE's
        if (r == 0x21c)
            for (int i = 0; i < 16; i++)
                if (nv >> i & 1) wifi_irq(d, i);
        return;
    }
    case 0x004: {  // MODE_RST
        const u16 old = q;
        q = nv;
        if (!(old & 1) && (nv & 1)) io[0x034 / 2] = 2, io[0x03c / 2] &= (u16)~0x200, io[0x27c / 2] = 5;
        if ((old & 1) && !(nv & 1)) io[0x03c / 2] |= 0x200, io[0x27c / 2] = 10;
        if (nv & 0x2000) io[0x056 / 2] = io[0x0c0 / 2] = io[0x0c4 / 2] = io[0x1a4 / 2] = io[0x278 / 2] = 0;
        return;
    }
    case 0x036:  // POWER_US
        q = nv & 3;
        return;
    case 0x03c: q = (u16)((q & 0x300) | (nv & 3)); return;
    case 0x040:  // POWERFORCE
        q = nv & 0x8001;
        if (nv & 0x8000) io[0x03c / 2] = (nv & 1) ? 0x200 : 0;
        return;
    case 0x070: {  // the memory written a half-word at a time
        const u32 at = io[0x068 / 2] & 0x1ffe;
        d.wifi_ram[at / 2] = nv;
        u32 next = at + 2;
        if (next == (u32)(io[0x074 / 2] & 0x1ffe)) next += io[0x076 / 2] * 2;
        io[0x068 / 2] = (u16)(next & 0x1ffe);
        return;
    }
    case 0x0ac: io[0x0b0 / 2] &= (u16)~nv; return;  // TXREQ: taken back, asked for
    case 0x0ae: io[0x0b0 / 2] |= nv; return;
    case 0x0b4: return;
    case 0x158: {  // the baseband's serial line: 5: write, 6: read
        q = nv;
        const u32 reg = nv & 0xff;
        const int op = nv >> 12, fixed = bb_fixed(reg);
        if (op == 5 && fixed < 0) d.wifi_bb[reg] = (u8)io[0x15a / 2];
        if (op == 6) io[0x15c / 2] = fixed >= 0 ? (u8)fixed : d.wifi_bb[reg];
        return;
    }
    case 0x15c: case 0x15e: case 0x180: return;
    default: q = nv & kept(r); return;
    }
}

}  // namespace ds
