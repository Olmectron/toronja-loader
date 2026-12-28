// The cartridge: its save (battery RAM, flash or EEPROM, told by the maker's library that writes it, whose name is in the program), and
// the clock some have.
#include "gba.h"
#include "cable.h"

#include <time.h>

namespace gbx {

static bool has(const Gba &g, const char *what) {
    const size_t n = strlen(what);
    const u8 *p = g.rom, *end = g.rom + g.rom_size - n;
    while (p < end && (p = (const u8 *)memchr(p, what[0], end - p))) {
        if (!memcmp(p, what, n)) return true;
        p++;
    }
    return false;
}

void cart_detect(Gba &g) {
    GbaState &s = g.s;
    s.save_kind = has(g, "EEPROM_V")                              ? SAVE_EEPROM
                  : has(g, "FLASH1M_V")                           ? SAVE_FLASH128
                  : has(g, "FLASH_V") || has(g, "FLASH512_V")     ? SAVE_FLASH64
                  : has(g, "SRAM_V") || has(g, "SRAM_F_V")        ? SAVE_SRAM
                                                                  : SAVE_NONE;
    g.has_rtc = has(g, "SIIRTC_V");
    memset(s.save, 0xff, sizeof s.save);
    s.ee_addr_bits = 0;
    static const char *const names[] = {"none found (battery RAM if it writes there)", "battery RAM", "flash, 64 KB", "flash, 128 KB", "EEPROM"};
    log("[cart] save: %s%s\n", names[s.save_kind], g.has_rtc ? "; it has a clock" : "");
}

std::vector<u8> gba_save_get(Gba &g) {
    static const u32 size[5] = {0, 0x8000, 0x10000, 0x20000, 0x2000};
    u32 n = size[g.s.save_kind];
    if (g.s.save_kind == SAVE_EEPROM && g.s.ee_addr_bits == 6) n = 0x200;
    return std::vector<u8>(g.s.save, g.s.save + n);
}
void gba_save_set(Gba &g, const std::vector<u8> &v) {
    if (v.empty()) return;
    memcpy(g.s.save, v.data(), v.size() < sizeof g.s.save ? v.size() : sizeof g.s.save);
    if (g.s.save_kind == SAVE_EEPROM && v.size() <= 0x200) g.s.ee_addr_bits = 6;
    if (g.s.save_kind == SAVE_FLASH64 && v.size() > 0x10000) g.s.save_kind = SAVE_FLASH128;
}
static void wrote(Gba &g) { g.save_dirty = true, g.save_quiet = 0; }

// ---------------------------------------------------------------- battery RAM and flash
u32 cart_save_read(Gba &g, u32 a) {
    GbaState &s = g.s;
    if (s.save_kind == SAVE_SRAM) return s.save[a & 0x7fff];
    if (s.save_kind != SAVE_FLASH64 && s.save_kind != SAVE_FLASH128) return 0xff;
    a &= 0xffff;
    if (s.flash_id && a < 2) return s.save_kind == SAVE_FLASH128 ? (a ? 0x13 : 0x62) : (a ? 0x1b : 0x32);  // (Sanyo's, Panasonic's)
    return s.save[s.flash_bank << 16 | a];
}
void cart_save_write(Gba &g, u32 a, u8 v) {
    GbaState &s = g.s;
    if (s.save_kind == SAVE_NONE) {
        s.save_kind = SAVE_SRAM;
        log("[cart] it writes to battery RAM: it gets one\n");
    }
    a &= 0xffff;
    if (s.save_kind == SAVE_SRAM) {
        s.save[a & 0x7fff] = v;
        return wrote(g);
    }
    if (s.save_kind == SAVE_EEPROM) return;
    switch (s.flash_state) {
    case 0:
        if (a == 0x5555 && v == 0xaa) s.flash_state = 1;
        else if (v == 0xf0) s.flash_id = false;
        return;
    case 1: s.flash_state = a == 0x2aaa && v == 0x55 ? 2 : 0; return;
    case 2:
        s.flash_state = 0;
        if (s.flash_erase && v == 0x30) {  // a sector
            memset(s.save + (s.flash_bank << 16 | (a & 0xf000)), 0xff, 0x1000);
            s.flash_erase = false;
            return wrote(g);
        }
        if (a != 0x5555) return;
        switch (v) {
        case 0x90: s.flash_id = true; return;
        case 0xf0: s.flash_id = false, s.flash_erase = false; return;
        case 0x80: s.flash_erase = true; return;
        case 0x10:
            if (!s.flash_erase) return;
            memset(s.save, 0xff, sizeof s.save);
            s.flash_erase = false;
            return wrote(g);
        case 0xa0: s.flash_state = 3; return;
        case 0xb0: s.flash_state = 4; return;
        }
        return;
    case 3:
        s.save[s.flash_bank << 16 | a] = v;
        s.flash_state = 0;
        return wrote(g);
    case 4:
        if (a == 0 && s.save_kind == SAVE_FLASH128) s.flash_bank = v & 1;
        s.flash_state = 0;
        return;
    }
}

// ---------------------------------------------------------------- EEPROM: a bit at a time, by DMA
enum { EE_IDLE, EE_COMMAND, EE_ADDRESS, EE_DATA, EE_STOP, EE_READ };
u32 cart_eeprom_read(Gba &g) {
    GbaState &s = g.s;
    if (s.ee_state != EE_READ) return 1;  // (ready)
    const u32 n = s.ee_count++;
    if (n < 4) return 0;
    const u32 bit = n - 4, at = (s.ee_addr * 8 + bit / 8) & 0x1fff;
    if (bit == 63) s.ee_state = EE_IDLE;
    return s.save[at] >> (7 - bit % 8) & 1;
}
void cart_eeprom_write(Gba &g, u32 bit, u32 dma) {
    GbaState &s = g.s;
    if (dma) {  // a DMA's length tells the chip's size
        if (!s.ee_addr_bits && (dma == 9 || dma == 73)) s.ee_addr_bits = 6;
        else if (!s.ee_addr_bits && (dma == 17 || dma == 81)) s.ee_addr_bits = 14;
        return;
    }
    const u32 width = s.ee_addr_bits ? s.ee_addr_bits : 14;
    switch (s.ee_state) {
    case EE_IDLE:
    case EE_READ:
        if (bit) s.ee_state = EE_COMMAND;
        return;
    case EE_COMMAND:
        s.ee_bits = bit;  // 1: read
        s.ee_state = EE_ADDRESS, s.ee_addr = 0, s.ee_count = 0;
        return;
    case EE_ADDRESS:
        s.ee_addr = s.ee_addr << 1 | bit;
        if (++s.ee_count < width) return;
        s.ee_addr &= 0x3ff;
        s.ee_count = 0, s.ee_buf = 0;
        s.ee_state = s.ee_bits ? EE_STOP : EE_DATA;
        return;
    case EE_DATA:
        s.ee_buf = s.ee_buf << 1 | bit;
        if (++s.ee_count == 64) s.ee_state = EE_STOP;
        return;
    case EE_STOP:
        if (s.ee_bits) {
            s.ee_state = EE_READ, s.ee_count = 0;
            return;
        }
        for (int i = 0; i < 8; i++) s.save[(s.ee_addr * 8 + i) & 0x1fff] = (u8)(s.ee_buf >> (56 - 8 * i));
        s.ee_state = EE_IDLE;
        return wrote(g);
    }
}

// ---------------------------------------------------------------- the clock (a Seiko S-3511A on the cartridge's four spare pins)
static u8 bcd(int v) { return (u8)(v / 10 << 4 | v % 10); }
enum { RTC_RESET, RTC_CONTROL, RTC_DATE, RTC_TIME };         // the commands, as they are sent: the highest bit first
static const u8 k_rtc_len[8] = {0, 1, 7, 3, 0, 0, 0, 0};  // their bytes (the others, alarms: none)
static void rtc_fill(Gba &g) {
    GbaState &s = g.s;
    const time_t now = (time_t)gba_clock(g);
    struct tm t;
    gmtime_r(&now, &t);
    const u8 all[7] = {bcd(t.tm_year % 100), bcd(t.tm_mon + 1), bcd(t.tm_mday), bcd(t.tm_wday), bcd(t.tm_hour), bcd(t.tm_min), bcd(t.tm_sec)};
    if (s.rtc_cmd == RTC_DATE) memcpy(s.rtc_data, all, 7);
    else if (s.rtc_cmd == RTC_TIME) memcpy(s.rtc_data, all + 4, 3);
    else s.rtc_data[0] = s.rtc_control | 0x40;  // (24 hours; the battery is good)
}
enum { RTC_IDLE, RTC_COMMAND, RTC_OUT, RTC_IN };
static void rtc_pins(Gba &g, u16 old) {
    GbaState &s = g.s;
    const u16 d = s.gpio_data;
    if (!(d & 4)) {
        s.rtc_state = RTC_IDLE;
        return;
    }
    if (!(old & 4)) {
        s.rtc_state = RTC_COMMAND, s.rtc_bits = 0, s.rtc_pos = 0;
        return;
    }
    const bool up = !(old & 1) && (d & 1), down = (old & 1) && !(d & 1);
    const u32 sio = d >> 1 & 1;
    switch (s.rtc_state) {
    case RTC_COMMAND:
        if (!up) return;
        s.rtc_bits = s.rtc_bits << 1 | sio;
        if (++s.rtc_pos < 8) return;
        // 0110ccc r; sent either end first
        if ((s.rtc_bits & 0xf0) != 0x60) {
            u32 r = 0;
            for (int i = 0; i < 8; i++) r |= (s.rtc_bits >> i & 1) << (7 - i);
            s.rtc_bits = r;
        }
        s.rtc_cmd = s.rtc_bits >> 1 & 7;
        s.rtc_state = s.rtc_bits & 1 ? RTC_OUT : RTC_IN;
        s.rtc_pos = 0;
        if ((s.rtc_bits & 0xf0) != 0x60) s.rtc_state = RTC_IDLE;
        else if (s.rtc_state == RTC_OUT) rtc_fill(g);
        else if (s.rtc_cmd == RTC_RESET) s.rtc_control = 0;
        return;
    case RTC_OUT:
        if (!down || s.rtc_pos >= 8u * k_rtc_len[s.rtc_cmd]) return;
        s.gpio_data = (u16)((d & ~2) | (s.rtc_data[s.rtc_pos / 8] >> (s.rtc_pos % 8) & 1) << 1);
        s.rtc_pos++;
        return;
    case RTC_IN:
        if (!up || s.rtc_pos >= 8u * k_rtc_len[s.rtc_cmd]) return;
        s.rtc_data[s.rtc_pos / 8] = (u8)((s.rtc_data[s.rtc_pos / 8] & ~(1 << s.rtc_pos % 8)) | sio << s.rtc_pos % 8);
        if (++s.rtc_pos == 8 && s.rtc_cmd == RTC_CONTROL) s.rtc_control = s.rtc_data[0] & 0x6a;
        return;  // (setting the time: the console's stays)
    }
}
bool cart_gpio_read(Gba &g, u32 a, u16 *v) {
    GbaState &s = g.s;
    if (!g.has_rtc || !(s.gpio_ctrl & 1) || a < 0xc4 || a > 0xc8) return false;
    *v = a == 0xc4 ? s.gpio_data & 15 : a == 0xc6 ? s.gpio_dir : s.gpio_ctrl;
    return true;
}
void cart_gpio_write(Gba &g, u32 a, u16 v) {
    GbaState &s = g.s;
    if (!g.has_rtc || a < 0xc4 || a > 0xc9) return;
    if (a == 0xc4) {
        const u16 old = s.gpio_data;
        s.gpio_data = (u16)((old & ~s.gpio_dir) | (v & s.gpio_dir)) & 15;
        rtc_pins(g, old);
    } else if (a == 0xc6) {
        s.gpio_dir = v & 15;
    } else {
        s.gpio_ctrl = v & 1;
        gba_costs(g);  // (the page that holds it is read here while it shows)
    }
}

}  // namespace gbx
