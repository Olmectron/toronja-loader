// The game card: its data, read with the commands a game sends once it runs (direct boot leaves the card in its last mode, where
// command B7 reads 512 bytes and B8 gives the chip ID), and the save memory behind the card's SPI (EEPROM or flash).
#include "dsi.h"

#include <stdio.h>

#include <algorithm>

namespace ds {

static Cpu &card_owner(Ds &d) { return (d.exmemcnt & 0x800) ? d.c7 : d.c9; }

static bool card_dma_waiting(Ds &d, Cpu &c) {
    Dma *dm = c.arm9 ? d.dma9 : d.dma7;
    for (int ch = 0; ch < 4; ch++) {
        const Dma &m = dm[ch];
        if (!m.active) continue;
        const u32 mode = c.arm9 ? (m.cnt >> 27) & 7 : ((m.cnt >> 28) & 3);
        if (mode == (c.arm9 ? 5u : 2u)) return true;
    }
    return false;
}

static void transfer_done(Ds &d) {
    d.romctrl &= ~0x80800000u;
    if (d.auxspicnt & 0x4000) raise_irq(card_owner(d), 19);
}

void cart_write_romctrl(Ds &d, Cpu &c, u32 v) {
    const bool start = (v >> 31) && !(d.romctrl >> 31);
    d.romctrl = (d.romctrl & 0x00800000) | (v & 0xff7fffff);
    if (!start) return;
    const u32 bs = (v >> 24) & 7;
    const u32 len = bs == 0 ? 0 : bs == 7 ? 4 : 0x100u << bs;
    const u8 *cmd = d.romcmd;
    d.rom_buf_len = len;
    d.rom_data_pos = 0;
    d.rom_left = len;
    const u32 n = d.rom.size();
    switch (cmd[0]) {
    case 0xb7: {
        u32 addr = (u32)cmd[1] << 24 | (u32)cmd[2] << 16 | (u32)cmd[3] << 8 | cmd[4];
        if (addr < 0x8000) addr = 0x8000 + (addr & 0x1ff);
        if ((addr & 0xfff) + len <= 0x1000 && len <= sizeof d.rom_buf) {
            d.rom.read(addr, d.rom_buf, len);
            break;
        }
        for (u32 i = 0; i < len && i < sizeof d.rom_buf; i++) {
            const u32 a = (addr & ~0xfffu) + ((addr + i) & 0xfff);
            d.rom_buf[i] = a < n ? d.rom[a] : 0xff;
        }
        break;
    }
    case 0xb8:
    case 0x90: {
        const u32 id = d.main_ram ? (u32)(d.main_ram[0x3ff800] | d.main_ram[0x3ff801] << 8) : 0xfc2;
        for (u32 i = 0; i < len && i < sizeof d.rom_buf; i += 4) memcpy(d.rom_buf + i, &id, 4);
        break;
    }
    case 0x00:  // the header, unencrypted
        for (u32 i = 0; i < len && i < sizeof d.rom_buf; i++) d.rom_buf[i] = d.rom[i & 0xfff];
        break;
    default:
        memset(d.rom_buf, 0xff, sizeof d.rom_buf);
        break;
    }
    if (!len) {
        transfer_done(d);
        return;
    }
    d.romctrl |= 0x00800000;  // a word ready
    Cpu &o = card_owner(d);
    while (d.rom_left && card_dma_waiting(d, o)) {
        const u32 before = d.rom_left;
        dma_trigger(o, o.arm9 ? 5 : 2);
        if (d.rom_left == before) break;
    }
    (void)c;
}

u32 cart_read_data(Ds &d, Cpu &c) {
    (void)c;
    if (!d.rom_left) return 0xffffffff;
    u32 v;
    memcpy(&v, d.rom_buf + d.rom_data_pos, 4);
    d.rom_data_pos += 4;
    d.rom_left -= 4;
    if (!d.rom_left) transfer_done(d);
    return v;
}

// ---------------------------------------------------------------- save memory
// What chip a card carries is written nowhere in it, so the game's own commands tell: after the command come 1, 2 or 3 address bytes
// and then the data. Most games begin by reading one byte at address 0 to see that the card answers, so the length of that first read
// says how many address bytes there are; the others move their data in multiples of 4. Until one settles it, the memory reads as blank.
static const u32 KIND_SIZE[4] = {0, 0x200, 0x10000, 0x40000};

static void save_become(Ds &d, int kind) {
    if (kind == d.save_kind && !d.save.empty()) return;
    log("[save] %s%s\n", kind == 1 ? "a 512-byte EEPROM" : kind == 2 ? "an EEPROM with 2-byte addresses" : "a flash, or an EEPROM with 3-byte addresses",
        d.save.empty() ? "" : d.save.size() > KIND_SIZE[kind] ? ": the file is longer, its beginning is used" : ": the file was of another kind, begun again");
    d.save_kind = kind;
    if (d.save.size() > KIND_SIZE[kind]) d.save.resize(KIND_SIZE[kind]);  // (some programs keep every game's save in a file of 512 KB)
    else d.save.assign(KIND_SIZE[kind], 0xff);
}

static void save_open(Ds &d) {
    if (d.save_opened) return;
    d.save_opened = true;
    d.save_kind = 0, d.save_sure = false;
    d.save.clear();
    d.save_ir = d.rom.size() > 0x10 && d.rom[0x0c] == 'I';  // (a card with an infrared port, the memory behind it)
    if (d.save_path.empty()) return;
    FILE *f = fopen(d.save_path.c_str(), "rb");
    if (!f) f = fopen((d.save_path + ".old").c_str(), "rb");  // (stopped between the two renames of save_flush)
    if (f) {
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0 && n <= 0x800000) {
            d.save.resize((size_t)n);
            if (fread(d.save.data(), 1, (size_t)n, f) != (size_t)n) d.save.clear();
            else d.save_kind = n <= 0x200 ? 1 : n <= 0x10000 ? 2 : 3;
            if (d.save_kind && d.save.size() < KIND_SIZE[d.save_kind] && d.save_kind == 1) d.save.resize(0x200, 0xff);
            // The first time this version opens a save, a copy stays beside it: a game that finds its save wrong erases it
            const std::string before = d.save_path + ".before";
            if (!d.save.empty()) d.save_sums = 4096;
            if (FILE *b = fopen(before.c_str(), "rb")) {
                fclose(b);
            } else if (!d.save.empty()) {
                FILE *w = fopen(before.c_str(), "wb");
                const bool whole = w && fwrite(d.save.data(), 1, d.save.size(), w) == d.save.size();
                if ((w && fclose(w)) || !whole) remove(before.c_str());
            }
        }
        fclose(f);
    }
}

void save_flush(Ds &d) {
    if (d.dsi) dsi_saves_flush(d);
    if (!d.save_dirty || d.save_path.empty()) return;
    // Beside the save first, and in its place only once it is whole: on a full card, writing over it left an empty file.
    const std::string part = d.save_path + ".new", old = d.save_path + ".old";
    FILE *f = fopen(part.c_str(), "wb");
    bool whole = f && fwrite(d.save.data(), 1, d.save.size(), f) == d.save.size();
    if (f && fclose(f)) whole = false;
    if (whole) {
        remove(old.c_str());
        rename(d.save_path.c_str(), old.c_str());  // (the card's file system doesn't rename over a file)
        whole = !rename(part.c_str(), d.save_path.c_str());
        if (whole) remove(old.c_str());
        else rename(old.c_str(), d.save_path.c_str());
    } else {
        remove(part.c_str());
    }
    if (whole != d.save_kept) log("[save] %s\n", whole ? "written again" : "it can't be written (is the card full?): the file keeps what it had");
    d.save_kept = whole;
    if (whole) d.save_dirty = false;
}

static u32 save_place(Ds &d, u32 a, bool write) {  // where in the memory, which grows to the next chip's size when the game goes further
    if (write && d.save_kind == 3 && a >= d.save.size() && a < 0x800000) {
        size_t n = d.save.size();
        while (n <= a) n *= 2;
        d.save.resize(n, 0xff);
    }
    return a < d.save.size() ? a : d.save_kind == 3 ? ~0u : a % (u32)d.save.size();
}

// a whole command, once the card is let go: what it writes or erases
static void save_command(Ds &d) {
    const u8 cmd = d.save_cmd;
    const std::vector<u8> &b = d.save_bytes;  // (what came after the command)
    const bool moves = cmd == 0x03 || cmd == 0x02 || cmd == 0x0a;
    if (!d.save_sure) {
        const bool first = cmd == 0x03 && b.size() >= 2 && b.size() <= 4 && std::all_of(b.begin(), b.end(), [](u8 v) { return !v; });
        const int n = cmd == 0xd8 || cmd == 0xdb || cmd == 0x9f ? 3 : first ? (int)b.size() - 1 : moves && b.size() > 3 && (b.size() & 3) ? (int)(b.size() & 3) : 0;
        if (n) save_become(d, n), d.save_sure = true;
    }
    if (cmd == 0x06) d.save_wen = true;
    if (cmd == 0x04) d.save_wen = false;
    if (cmd != 0x02 && cmd != 0x0a && cmd != 0xd8 && cmd != 0xdb) return;
    if (!d.save_kind) save_become(d, 2);  // (a write that says nothing of its kind: the commonest)
    const size_t n = (size_t)d.save_kind;
    if (b.size() >= n && d.save_wen) {
        u32 a = 0;
        for (size_t i = 0; i < n; i++) a = a << 8 | b[i];
        if (d.save_kind == 1) a = (a & 0xff) | (cmd == 0x0a ? 0x100 : 0);
        if (cmd == 0xd8 || cmd == 0xdb) {
            const u32 size = cmd == 0xd8 ? 0x10000 : 0x100;
            a &= ~(size - 1);
            for (u32 i = 0; i < size; i++) {
                const u32 at = save_place(d, a + i, true);
                if (at != ~0u) d.save[at] = 0xff;
            }
        } else {
            for (size_t i = n; i < b.size(); i++) {
                const u32 at = save_place(d, a + (u32)(i - n), true);
                if (at != ~0u) d.save[at] = b[i];
            }
        }
        d.save_dirty = true;
    }
    d.save_wen = false;
}

void cart_spi_write(Ds &d, u8 v) {
    if (d.dsi) return (void)(d.auxspidata = 0xff);  // (a DSi's own game has no card)
    save_open(d);
    const bool hold = d.auxspicnt & 0x40;
    u8 out = 0xff;
    if (d.save_ir && d.save_step == 0 && !d.save_ir_on) {  // the infrared chip's own command first: 0 passes the rest on to the memory
        d.save_ir_cmd = v;
        d.save_ir_on = true;
        d.auxspidata = 0xff;
        if (!hold) d.save_ir_on = false;
        return;
    }
    if (d.save_ir && d.save_ir_cmd != 0) {
        d.auxspidata = d.save_ir_cmd == 0x08 ? 0xaa : 0;  // (its ID; and nothing received)
        if (!hold) d.save_ir_on = false, d.save_step = 0;
        return;
    }
    if (d.save_step == 0) {
        d.save_cmd = v;
        d.save_addr = v == 0x0b && d.save_kind == 1 ? 1 : 0;
        d.save_bytes.clear();
        d.save_step = 1;
    } else {
        const int s = d.save_step++;
        const int n = d.save_kind;
        switch (d.save_cmd) {
        case 0x05: out = (u8)((d.save_wen ? 2 : 0) | (n == 1 ? 0xf0 : 0)); break;  // status
        case 0x9f: {  // (the flash's maker and size)
            const u8 id[3] = {0x20, 0x40, (u8)(d.save.size() > 0x80000 ? 0x14 : d.save.size() > 0x40000 ? 0x13 : 0x12)};
            out = s <= 3 ? id[s - 1] : 0;
            break;
        }
        case 0x03:
        case 0x0b:
            if (d.save_bytes.size() < 8192) d.save_bytes.push_back(v);
            if (!n) break;
            if (s <= n) d.save_addr = d.save_addr << 8 | v;
            else if (n == 3 && d.save_cmd == 0x0b && s == 4) break;  // a dummy byte
            else {
                const u32 at = save_place(d, d.save_addr++, false);
                if (at != ~0u) out = d.save[at];
            }
            break;
        default:
            if (d.save_bytes.size() < 8192) d.save_bytes.push_back(v);
            break;
        }
    }
    d.auxspidata = out;
    if (!hold) {
        save_command(d);
        d.save_step = 0;
        d.save_ir_on = false;
    }
}

}  // namespace ds
