// What the ARM7 reaches through SPI: the power manager, the firmware's flash (a made-up one: the user's settings, no Nintendo code)
// and the touch screen's converter. And the real-time clock on its own serial lines.
#include "dsi.h"

#include <time.h>

namespace ds {

static u16 crc16_buf(const u8 *p, u32 n, u16 crc) {
    for (u32 i = 0; i < n; i++) {
        crc ^= p[i];
        for (int j = 0; j < 8; j++) {
            const bool carry = crc & 1;
            crc >>= 1;
            if (carry) crc ^= 0xa001;
        }
    }
    return crc;
}

// the touch calibration the user settings hold: two points, their converter values and their pixels
static const u16 ADC_X1 = 0x0200, ADC_Y1 = 0x0200, ADC_X2 = 0x0e00, ADC_Y2 = 0x0800;
static const u8 SCR_X1 = 0x10, SCR_Y1 = 0x10, SCR_X2 = 0xf0, SCR_Y2 = 0xb0;

void firmware_build(Ds &d) {
    std::vector<u8> &f = d.firmware;
    f.assign(0x40000, 0xff);
    auto p16 = [&](u32 o, u16 v) { f[o] = (u8)v, f[o + 1] = (u8)(v >> 8); };
    for (u32 i = 0; i < 0x200; i++) f[i] = 0;
    f[0x08] = 'M', f[0x09] = 'A', f[0x0a] = 'C', f[0x0b] = 'P';
    f[0x1d] = d.dsi ? 0x57 : 0x20;  // a DS Lite (or a DSi)
    p16(0x20, 0x3fe00 >> 3);     // where the user settings are
    p16(0x2c, 0x138);            // the wifi settings' length
    memcpy(&f[0x36], d.mac, 6);
    p16(0x3c, 0x3ffe);           // channels
    p16(0x3e, 0xffff);
    f[0x40] = 3, f[0x41] = 0x94, f[0x42] = 0x29, f[0x43] = 2;  // the radio's kind and the sizes of its tables (left at 0: wifi.cpp)
    p16(0x2a, crc16_buf(&f[0x2c], 0x138, 0));
    // the three access points: none set up (games check each one's sum, and write it again when it's wrong)
    for (u32 o = 0x3fa00; o < 0x3fd00; o += 0x100) {
        memset(&f[o], 0, 0x100);
        f[o + 0xe7] = 0xff;
        p16(o + 0xfe, crc16_buf(&f[o], 0xfe, 0));
    }
    // user settings, twice (the newer by its count)
    u8 u[0x100];
    memset(u, 0, sizeof u);
    u[0x00] = 5;                 // version
    u[0x02] = 11;                // favourite colour
    u[0x03] = 1, u[0x04] = 1;    // birthday
    int letters = 0;
    for (; letters < 10 && d.nick[letters]; letters++) u[0x06 + letters * 2] = (u8)d.nick[letters], u[0x07 + letters * 2] = (u8)(d.nick[letters] >> 8);
    u[0x1a] = (u8)letters;
    u[0x58] = (u8)ADC_X1, u[0x59] = ADC_X1 >> 8, u[0x5a] = (u8)ADC_Y1, u[0x5b] = ADC_Y1 >> 8, u[0x5c] = SCR_X1, u[0x5d] = SCR_Y1;
    u[0x5e] = (u8)ADC_X2, u[0x5f] = ADC_X2 >> 8, u[0x60] = (u8)ADC_Y2, u[0x61] = ADC_Y2 >> 8, u[0x62] = SCR_X2, u[0x63] = SCR_Y2;
    u[0x64] = (u8)((d.language & 7) | 0x08 | 0x30);  // the language; backlight; GBA slot mode (bits 4-5: max brightness)
    u[0x66] = 0x14;              // year 2020 (only the last two digits)
    u[0x70] = 1;                 // the count
    const u16 crc = crc16_buf(u, 0x70, 0xffff);
    u[0x72] = (u8)crc, u[0x73] = crc >> 8;
    memset(&u[0x74], 0xff, 0x8c);
    if (d.dsi) {                 // (the longer settings, which a DSi's games want: the language again and those there are)
        memset(&u[0x74], 0, 0x8c);
        u[0x74] = 1, u[0x75] = d.language & 7, u[0x76] = 0x3e | 1 << (d.language & 7);
        const u16 more = crc16_buf(&u[0x74], 0x8a, 0xffff);
        u[0xfe] = (u8)more, u[0xff] = more >> 8;
    }
    memcpy(&f[0x3fe00], u, 0x100);
    u[0x70] = 0;
    memcpy(&f[0x3ff00], u, 0x100);
    // (the newer one: the first; both say the same)
    memcpy(&f[0x3ff00], &f[0x3fe00], 0x100);
}

static u16 touch_adc(Ds &d, bool x) {
    if (!d.touching) return x ? 0 : 0xfff;
    if (x) return (u16)(ADC_X1 + ((int)d.touch_x - SCR_X1) * (ADC_X2 - ADC_X1) / (SCR_X2 - SCR_X1));
    return (u16)(ADC_Y1 + ((int)d.touch_y - SCR_Y1) * (ADC_Y2 - ADC_Y1) / (SCR_Y2 - SCR_Y1));
}

void spi_write(Ds &d, u8 v) {
    const int dev = (d.spicnt >> 8) & 3;
    const bool hold = d.spicnt & 0x800;
    u8 out = 0;
    switch (dev) {
    case 0: {  // power manager
        if (d.spi_dev_step == 0) {
            d.pm_reg = v & 7;
            d.pm_read = v & 0x80;
            d.spi_dev_step = 1;
        } else {
            if (d.pm_read) out = d.pm_regs[d.pm_reg];
            else d.pm_regs[d.pm_reg] = v;
            if (d.pm_reg == 0 && !d.pm_read && (v & 0x40)) log("[ds] the game asked the power manager to turn the console off\n");
        }
        break;
    }
    case 1: {  // firmware flash
        if (d.spi_dev_step == 0) {
            d.fw_cmd = v;
            d.fw_addr = 0;
            d.fw_step = 0;
            d.spi_dev_step = 1;
            if (v == 0x06) d.fw_wen = true;
            if (v == 0x04) d.fw_wen = false;
        } else {
            switch (d.fw_cmd) {
            case 0x02:  // a page programmed, or written (erased first), or erased
            case 0x0a:
            case 0xdb:
            case 0xd8:
                if (d.fw_step < 3) d.fw_addr = (d.fw_addr << 8) | v;
                if (d.fw_step == 2 && d.fw_wen && (d.fw_cmd == 0xdb || d.fw_cmd == 0xd8)) {
                    const u32 size = d.fw_cmd == 0xd8 ? 0x10000 : 0x100;
                    memset(&d.firmware[d.fw_addr & 0x3ffff & ~(size - 1)], 0xff, size);
                }
                if (d.fw_step >= 3 && d.fw_wen && (d.fw_cmd == 0x02 || d.fw_cmd == 0x0a)) {
                    d.firmware[d.fw_addr & 0x3ffff] = v;
                    d.fw_addr = (d.fw_addr & ~0xffu) | ((d.fw_addr + 1) & 0xff);  // (round in its page)
                }
                d.fw_step++;
                break;
            case 0x03:
            case 0x0b:
                if (d.fw_step < 3) d.fw_addr = (d.fw_addr << 8) | v;
                else if (d.fw_cmd == 0x0b && d.fw_step == 3) {
                } else out = d.firmware[d.fw_addr++ & 0x3ffff];
                d.fw_step++;
                break;
            case 0x05: out = d.fw_wen ? 2 : 0; break;
            case 0x9f: {
                static const u8 id[3] = {0x20, 0x40, 0x12};
                out = d.fw_step < 3 ? id[d.fw_step] : 0;
                d.fw_step++;
                break;
            }
            default: break;
            }
        }
        break;
    }
    case 2: {  // touch screen converter (TSC2046): a command, then the 12-bit result in two bytes
        if (d.dsi && !d.dsi->tsc_old) {
            out = dsi_tsc(d, v, touch_adc(d, true), touch_adc(d, false));
            break;
        }
        if (d.spi_dev_step == 1) out = (u8)(d.tsc_val >> 5);
        else if (d.spi_dev_step == 2) out = (u8)(d.tsc_val << 3);
        if (v & 0x80) {
            const int ch = (v >> 4) & 7;
            d.tsc_cmd = v;
            switch (ch) {
            case 1: d.tsc_val = touch_adc(d, false); break;
            case 5: d.tsc_val = touch_adc(d, true); break;
            case 0: d.tsc_val = 0x300; break;   // temperature
            case 6: d.tsc_val = 0x800; break;   // the microphone: silence
            default: d.tsc_val = d.touching ? 0x800 : 0; break;
            }
            d.spi_dev_step = 1;
        } else {
            d.spi_dev_step = d.spi_dev_step == 1 ? 2 : 0;
        }
        break;
    }
    default: break;
    }
    d.spidata = out;
    if (!hold && dev == 1 && (d.fw_cmd == 0x02 || d.fw_cmd == 0x0a || d.fw_cmd == 0xdb || d.fw_cmd == 0xd8)) d.fw_wen = false;
    if (!hold && dev != 2) d.spi_dev_step = 0;
    if (d.spicnt & 0x4000) raise_irq(d.c7, 23);
}

// ---------------------------------------------------------------- RTC
static u8 bcd(int v) { return (u8)((v / 10) << 4 | (v % 10)); }

static void rtc_command(Ds &d) {
    u8 cmd = d.rtc_cmd;
    if ((cmd & 0xf0) != 0x60) {  // sent the other way round
        u8 r = 0;
        for (int i = 0; i < 8; i++) r |= ((cmd >> i) & 1) << (7 - i);
        cmd = r;
    }
    d.rtc_cmd = cmd;
    const int which = (cmd >> 1) & 7;
    d.rtc_out_n = 0;
    if (!(cmd & 1)) return;  // a write: the bytes follow
    static const char *fixed = getenv("DS_CLOCK");  // (seconds since 1970: the same time each run, for comparing runs)
    const time_t now = fixed ? (time_t)atoll(fixed) : time(nullptr);
    struct tm t;
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    switch (which) {
    case 0: d.rtc_out[0] = d.rtc_status1 | 2; d.rtc_out_n = 1; break;  // 24-hour
    case 1: d.rtc_out[0] = d.rtc_status2; d.rtc_out_n = 1; break;
    case 2:
        d.rtc_out[0] = bcd(t.tm_year % 100), d.rtc_out[1] = bcd(t.tm_mon + 1), d.rtc_out[2] = bcd(t.tm_mday);
        d.rtc_out[3] = bcd(t.tm_wday), d.rtc_out[4] = bcd(t.tm_hour) | (t.tm_hour >= 12 ? 0x40 : 0), d.rtc_out[5] = bcd(t.tm_min),
        d.rtc_out[6] = bcd(t.tm_sec);
        d.rtc_out_n = 7;
        break;
    case 3:
        d.rtc_out[0] = bcd(t.tm_hour) | (t.tm_hour >= 12 ? 0x40 : 0), d.rtc_out[1] = bcd(t.tm_min), d.rtc_out[2] = bcd(t.tm_sec);
        d.rtc_out_n = 3;
        break;
    default: d.rtc_out[0] = 0; d.rtc_out_n = 1; break;
    }
}

void rtc_write(Ds &d, u16 v) {
    const u16 old = d.rtc;
    d.rtc = (u16)((v & 0xfff6) | (old & 1));  // (bit 0 as the RTC drives it, when it's an input)
    if (v & 0x10) d.rtc = (u16)((d.rtc & ~1u) | (v & 1));
    const bool cs = v & 4, sck = v & 2, old_sck = old & 2, old_cs = old & 4;
    if (!cs) {
        d.rtc_bit = d.rtc_byte = 0;
        d.rtc_shift = 0;
        return;
    }
    if (!old_cs) {
        d.rtc_bit = d.rtc_byte = 0;
        d.rtc_shift = 0;
    }
    if (sck == old_sck) return;
    if (v & 0x10) {  // the game sends a bit: taken as the clock rises
        if (!sck) return;
        d.rtc_shift |= (u32)(v & 1) << d.rtc_bit;
        if (++d.rtc_bit == 8) {
            const u8 b = (u8)d.rtc_shift;
            d.rtc_bit = 0, d.rtc_shift = 0;
            if (d.rtc_byte == 0) {
                d.rtc_cmd = b;
                rtc_command(d);
            } else {
                const int which = (d.rtc_cmd >> 1) & 7;
                if (which == 0 && d.rtc_byte == 1) d.rtc_status1 = b & 0x0e;
                if (which == 1 && d.rtc_byte == 1) d.rtc_status2 = b;
            }
            d.rtc_byte++;
        }
    } else if (!sck) {  // the game reads a bit: there as the clock falls, and kept until it falls again (some games look before it rises)
        const int idx = d.rtc_byte - 1;
        const u8 b = idx >= 0 && idx < d.rtc_out_n ? d.rtc_out[idx] : 0;
        d.rtc = (u16)((d.rtc & ~1u) | ((b >> d.rtc_bit) & 1));
        if (++d.rtc_bit == 8) d.rtc_bit = 0, d.rtc_byte++;
    }
}

}  // namespace ds
