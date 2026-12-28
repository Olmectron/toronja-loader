#include "psg.h"

namespace gbx {

static const u8 k_duty[4] = {0x80, 0x81, 0xe1, 0x7e};  // (bit n: high in the wave's step n)
static const u8 k_or[0x17] = {0x80, 0x3f, 0x00, 0xff, 0xbf, 0xff, 0x3f, 0x00, 0xff, 0xbf, 0x7f, 0xff,
                              0x9f, 0xff, 0xbf, 0xff, 0xff, 0x00, 0x00, 0xbf, 0x00, 0x00, 0x70};

void Psg::reset(bool adv, bool colour, int shift_, u64 now) {
    memset(this, 0, sizeof *this);
    advance = adv, cgb = colour, shift = shift_;
    t = now >> shift, seq_at = t + 8192;
    power = true;
    for (Channel &c : ch) c.next = ~0ull;
    lfsr = 0x7fff;
    scale = 1;
}

void Psg::set_out(int c, u64 at, Blip &b) {
    const u8 vol = reg[0x14], sides = reg[0x15];
    const s32 l = ch[c].dac && power ? ch[c].level : 0;
    for (int s = 0; s < 2; s++) {
        const bool here = sides >> (c + (s ? 0 : 4)) & 1;  // (left: the high half)
        const s32 v = here ? l * ((s ? vol & 7 : (vol >> 4) & 7) + 1) * scale : 0;
        if (v != out[s][c]) b.add(s, at << shift, v - out[s][c]), out[s][c] = v;
    }
}
void Psg::mix(Blip &b) {
    for (int c = 0; c < 4; c++) set_out(c, t, b);
}
void Psg::level(int c, u8 v, u64 at, Blip &b) {
    if (ch[c].level == v) return;
    ch[c].level = v;
    set_out(c, at, b);
}
u64 Psg::period(int c) const {
    if (c < 2) return (2048 - ch[c].freq) * 4;
    if (c == 2) return (2048 - ch[2].freq) * 2;
    const u32 r = reg[0x12] & 7, s = reg[0x12] >> 4;
    if (s >= 14) return ~0ull >> 2;
    return (u64)(r ? r * 16 : 8) << s;
}
void Psg::stop(int c, u64 at, Blip &b) {
    ch[c].on = false, ch[c].next = ~0ull;
    level(c, 0, at, b);
}

u32 Psg::sweep_next(u64 at, Blip &b) {
    const u32 d = sweep_freq >> (reg[0] & 7);
    u32 f;
    if (reg[0] & 8) f = sweep_freq - d, sweep_neg = true;
    else f = sweep_freq + d;
    if (f > 2047) stop(0, at, b);
    return f;
}
void Psg::clock_length(int c, u64 at, Blip &b) {
    if (ch[c].length_on && ch[c].length && !--ch[c].length) stop(c, at, b);
}

void Psg::sequence(Blip &b) {
    const u64 at = seq_at;
    seq_at += 8192;
    const u32 s = seq;
    seq = (seq + 1) & 7;
    if (!(s & 1))
        for (int c = 0; c < 4; c++) clock_length(c, at, b);
    if ((s & 3) == 2 && sweep_on && ch[0].on) {
        if (sweep_timer) sweep_timer--;
        if (!sweep_timer) {
            const u32 p = (reg[0] >> 4) & 7;
            sweep_timer = p ? p : 8;
            if (p) {
                const u32 f = sweep_next(at, b);
                if (f <= 2047 && (reg[0] & 7)) {
                    sweep_freq = ch[0].freq = f;
                    reg[3] = (u8)f, reg[4] = (u8)((reg[4] & ~7) | f >> 8);
                    sweep_next(at, b);
                }
            }
        }
    }
    if (s == 7)
        for (int c = 0; c < 4; c++) {
            if (c == 2) continue;
            const u8 e = reg[c * 5 + 2];
            Channel &h = ch[c];
            if (!h.on || !(e & 7)) continue;
            if (h.env_timer) h.env_timer--;
            if (h.env_timer) continue;
            h.env_timer = e & 7;
            if (e & 8) {
                if (h.vol < 15) h.vol++;
            } else if (h.vol) {
                h.vol--;
            }
        }
}

void Psg::run(u64 to_, Blip &b) {
    const u64 to = to_ >> shift;
    while (t < to) {
        const u64 end = seq_at < to ? seq_at : to;
        if (power)
            for (int c = 0; c < 4; c++) {
                Channel &h = ch[c];
                if (!h.on) continue;
                const u64 p = period(c);
                if (c < 2) {
                    const u8 d = k_duty[reg[c * 5 + 1] >> 6];
                    level(c, d >> h.pos & 1 ? h.vol : 0, t, b);  // (its volume may have changed)
                    while (h.next <= end) h.pos = (h.pos + 1) & 7, level(c, d >> h.pos & 1 ? h.vol : 0, h.next, b), h.next += p;
                } else if (c == 2) {
                    if (p < 32 && !advance) {  // (above hearing: its average)
                        h.next = end + p;
                        continue;
                    }
                    const u32 mode = (reg[0xc] >> 5) & 3;
                    const u32 steps = advance && (reg[0xa] & 0x20) ? 64 : 32;
                    while (h.next <= end) {
                        h.pos = (h.pos + 1) & (steps - 1);
                        const u32 bank = advance ? ((reg[0xa] >> 6 & 1) + (h.pos >> 5)) & 1 : 0;
                        u8 v = wave[bank][(h.pos & 31) >> 1];
                        v = h.pos & 1 ? v & 15 : v >> 4;
                        v = advance && (reg[0xc] & 0x80) ? v * 3 >> 2 : mode ? v >> (mode - 1) : 0;
                        level(2, v, h.next, b);
                        h.next += p;
                    }
                } else {
                    level(3, lfsr & 1 ? 0 : h.vol, t, b);
                    while (h.next <= end) {
                        const u16 x = (lfsr ^ lfsr >> 1) & 1;
                        lfsr = (u16)(lfsr >> 1 | x << 14);
                        if (reg[0x12] & 8) lfsr = (u16)((lfsr & ~0x40) | x << 6);
                        level(3, lfsr & 1 ? 0 : h.vol, h.next, b);
                        h.next += p;
                    }
                }
            }
        t = end;
        if (t == seq_at) {
            if (power) sequence(b);
            else seq_at += 8192;
        }
    }
}

void Psg::trigger(int c, Blip &b) {
    Channel &h = ch[c];
    h.on = h.dac;
    if (!h.length) {
        h.length = c == 2 ? 256 : 64;
        if (h.length_on && (seq & 1)) h.length--;
    }
    h.next = t + period(c);
    if (c == 2) {
        h.pos = 0;
        h.next += 6;
    } else {
        const u8 e = reg[c * 5 + 2];
        h.vol = e >> 4;
        h.env_timer = (e & 7) ? e & 7 : 8;
    }
    if (c == 3) lfsr = 0x7fff;
    if (c == 0) {
        sweep_freq = h.freq, sweep_neg = false;
        const u32 p = (reg[0] >> 4) & 7;
        sweep_timer = p ? p : 8;
        sweep_on = p || (reg[0] & 7);
        if (reg[0] & 7) sweep_next(t, b);
    }
    if (!h.on) stop(c, t, b);
}

u8 Psg::read(u32 r) const {
    if (r >= 0x20) {
        if (advance) return wave[(reg[0xa] >> 6 & 1) ^ 1][r - 0x20];  // (the bank not playing)
        if (ch[2].on) return cgb ? wave[0][ch[2].pos >> 1] : 0xff;
        return wave[0][r - 0x20];
    }
    if (r > 0x16) return 0xff;
    if (r == 0x16) {
        u8 v = power ? 0x80 : 0;
        for (int c = 0; c < 4; c++) v |= (u8)(ch[c].on << c);
        return advance ? v : v | 0x70;
    }
    return advance ? reg[r] & (r == 0xa ? 0xff : (u8)~(k_or[r] & (r % 5 == 1 ? 0x3f : 0xff))) : reg[r] | k_or[r];
}

void Psg::write(u32 r, u8 v, Blip &b) {  // (run first, by the caller)
    if (r >= 0x20) {
        if (advance) wave[(reg[0xa] >> 6 & 1) ^ 1][r - 0x20] = v;
        else if (!ch[2].on) wave[0][r - 0x20] = v;
        else if (cgb) wave[0][ch[2].pos >> 1] = v;
        return;
    }
    if (r > 0x16) return;
    if (r == 0x16) {
        const bool on = v & 0x80;
        if (power && !on) {
            for (int c = 0; c < 4; c++) stop(c, t, b);
            const u32 len[4] = {ch[0].length, ch[1].length, ch[2].length, ch[3].length};
            for (int i = 0; i < 0x16; i++) reg[i] = 0;
            for (int c = 0; c < 4; c++) {
                ch[c] = Channel();
                ch[c].next = ~0ull;
                if (!cgb && !advance) ch[c].length = len[c];
            }
            sweep_on = false;
            power = false;
            mix(b);
        } else if (!power && on) {
            power = true;
            seq = 0;
        }
        return;
    }
    if (!power) {  // (the first Game Boy still takes the lengths)
        if (!cgb && !advance && (r == 1 || r == 6 || r == 0xb || r == 0x10)) {
            const int c = (int)r / 5;
            ch[c].length = c == 2 ? 256 - v : 64 - (v & 63);
        }
        return;
    }
    const u8 old = reg[r];
    reg[r] = v;
    if (r == 0x14 || r == 0x15) return mix(b);
    const int c = (int)r / 5;
    Channel &h = ch[c];
    switch (r % 5) {
    case 0:
        if (c == 0 && (old & 8) && !(v & 8) && sweep_neg) stop(0, t, b);
        if (c == 2) {
            h.dac = v & 0x80;
            if (!h.dac) stop(2, t, b);
        }
        break;
    case 1: h.length = c == 2 ? 256 - v : 64 - (v & 63); break;
    case 2:
        if (c == 2) break;
        h.dac = v & 0xf8;
        if (!h.dac) stop(c, t, b);
        break;
    case 3: h.freq = (h.freq & 0x700) | v; break;
    case 4: {
        if (c < 3) h.freq = (h.freq & 0xff) | (v & 7) << 8;
        const bool was = h.length_on;
        h.length_on = v & 0x40;
        if (!was && h.length_on && (seq & 1) && h.length) {  // (between two of the length's clocks: one more)
            if (!--h.length && !(v & 0x80)) stop(c, t, b);
        }
        if (v & 0x80) trigger(c, b);
        break;
    }
    }
    if (c == 3 && r == 0x12 && h.on) h.next = t + period(3);
}

}  // namespace gbx
