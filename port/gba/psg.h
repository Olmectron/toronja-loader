// The Game Boy's four sound channels (two squares, a wave from memory, noise), which the Advance has too. Their registers are kept by
// the Game Boy's names: NR10 is 0, NR52 is 0x16, the wave memory 0x20 to 0x2f (0xFF10 on).
#pragma once
#include "blip.h"

namespace gbx {

struct Psg {
    u8 reg[0x30];
    u8 wave[2][16];   // (the Advance's two banks)
    bool advance;     // the Advance's rules
    bool cgb;
    bool power;
    u32 seq;          // the 512 Hz sequencer's step
    u64 t, seq_at;    // brought up to date to t; the next step's time. Both in 4.194304 MHz cycles
    int shift;        // the machine's own cycles in one of those (as a shift), for the output's time
    struct Channel {
        bool on, dac;
        u32 length;
        bool length_on;
        u8 vol, env_timer;
        bool env_done;
        u32 freq, pos;
        u64 next;     // when it next moves on
        u8 level;     // 0 to 15
    } ch[4];
    // the first channel's sweep
    u32 sweep_freq;
    u8 sweep_timer;
    bool sweep_on, sweep_neg;
    u16 lfsr;
    s32 out[2][4];    // what each side has of each channel
    s32 scale;        // a level's size in the output

    void reset(bool adv, bool colour, int shift_, u64 now);
    void run(u64 to, Blip &b);
    u8 read(u32 r) const;
    void write(u32 r, u8 v, Blip &b);
    void mix(Blip &b);  // after a change of the volumes or the sides

private:
    void level(int c, u8 v, u64 at, Blip &b);
    void set_out(int c, u64 at, Blip &b);
    void sequence(Blip &b);
    void clock_length(int c, u64 at, Blip &b);
    void trigger(int c, Blip &b);
    u32 sweep_next(u64 at, Blip &b);
    u64 period(int c) const;
    void stop(int c, u64 at, Blip &b);
};

}  // namespace gbx
