// A DSi's own half: what a game of its shop finds beyond a DS (Ds::dsi, null for a DS's game). Its memory and registers, the new DMA, the AES
// engine and the small chips are in dsi.cpp; its internal memory, a made-up one, and the game's saves in it, in dsi_nand.cpp.
#pragma once
#include "ds.h"

#include <memory>

namespace ds {

struct Disk;  // the internal memory (dsi_nand.cpp)

struct Ndma {
    u32 src, dst, total, block, timing, fill, cnt;  // as written
    u32 cur_src, cur_dst, left;
    bool busy;
};

// An SD controller: 0x4004800, with the internal memory on its port 1 and an empty slot on 0; and 0x4004a00, the new wireless's, with nothing
struct Sd {
    u16 reg[0x100] = {};
    u32 status = 0, mask = 0x8b7f031d, err = 0;
    u8 resp[16] = {};
    u16 irq32 = 0;                  // (0x100: its enables and mode, without the two flags)
    u8 buf[512] = {};               // the block on its way: a FIFO for both widths
    u32 at = 0, have = 0;           // the bytes of it already moved, and how many there are (reading) or are wanted (writing)
    int doing = 0;                  // a block transfer: 1 to the console, 2 to the card
    u32 lba = 0, blocks = 0;
    const u8 *data = nullptr;       // (what it reads isn't the disk: a register of the card)
    u64 cmd_at = ~0ull, block_at = ~0ull;  // when the command's answer, the next block or the transfer's end comes
    bool ending = false, irq_was = false;
    int state = 4;                  // the card's (4: tran)
};

struct Aes {
    u32 cnt = 0, blocks = 0;
    u32 in[16], out[16];
    int nin = 0, nout = 0;
    u8 iv[16] = {}, mac[16] = {}, key[4][48] = {};
    u8 round[176] = {};
    bool plain = true;              // the internal memory's own key: both ends are here, and it is kept plain
    u8 ctr[16] = {}, cbc[16] = {};
    u32 extra = 0, data = 0;        // blocks still to come
    bool macs = false, moving = false;
};

struct Dsi {
    Dsi() = default;
    Dsi(const Dsi &) = delete;
    u8 header[0x1000] = {};
    // SCFG
    u16 rom = 0x0501, clk[2] = {}, rst[2] = {}, mc = 0x11, mc_delay[2] = {}, wl = 1;
    u32 ext[2] = {};
    // the new shared memory: A in four pieces of 64 KB, B and C in eight of 32 KB
    std::vector<u8> wram_kept;
    u8 *wram = nullptr;
    u8 slot[20] = {};
    u32 window[2][3] = {}, protect = 0;
    // the ARM7's second set of interrupts. While one of them is waiting, its first set shows bit 26, which nothing else uses (IE2_BIT)
    u32 ie2 = 0, if2 = 0;
    Ndma dma[2][4] = {};
    u32 dma_all[2] = {};
    Aes aes;
    Sd sd[2];
    std::shared_ptr<Disk> disk;
    // I2C
    u8 i2c_data = 0, i2c_cnt = 0, i2c_dev = 0, i2c_at = 0;
    int i2c_step = 0;
    u8 bptwl[256] = {};
    // sound, microphone, buttons' chip, and what else is only kept
    u16 sndex = 0x8008, mic = 0;
    u32 mic_have = 0;
    u64 mic_at = ~0ull;
    u8 gpio[6] = {};
    u8 other[2][0x1000] = {};
    // the touch screen's chip (SPI)
    bool tsc_old = false;           // as a DS's
    bool again = false;             // it asked to be started again (done between two frames)
    u8 tsc_page = 0, tsc_at = 0, tsc[256][128] = {};
    bool tsc_reads = false;
    int tsc_step = 0, tsc_n = 0;
    u16 tsc_xy[10] = {};
    // private.sav (public.sav is Ds::save)
    std::vector<u8> priv;
    bool priv_dirty = false;
};

constexpr u32 IE2_BIT = 1u << 26;

// dsi.cpp
bool dsi_load(Ds &d, std::string *err);          // the card image is a DSi's: its header, looked at
void dsi_reset(Ds &d);                           // before the memory is mapped, everything as when turned on
void dsi_boot(Ds &d);                            // the end of reset: as the DSi's own menu starts a game
void dsi_again(Ds &d);                           // starts it again, as it asked
void dsi_map(Ds &d, Cpu &c);                     // the new shared memory's pages
u16 dsi_read16(Cpu &c, u32 a);                   // 0x4004000-0x4004fff, and IE2, IF2
u32 dsi_read32(Cpu &c, u32 a);
void dsi_write16(Cpu &c, u32 a, u16 v, u16 mask);
bool dsi_write32(Cpu &c, u32 a, u32 v);          // false: as two halves
void dsi_run(Ds &d);                             // Ds::sys_cycles has reached Ds::dsi_next
void dsi_soon(Ds &d, u64 at);                    // something is due then
void raise_irq2(Ds &d, int bit);
void dsi_irq_written(Ds &d);                     // the ARM7 wrote its first set's registers
void dsi_geometry(Ds &d);                        // the geometry's FIFO can take more
bool ndma_start(Cpu &c, int mode);               // something is ready for the channels that wait for it. True: one of them went
bool dsi_dma_place(u32 &a);                      // what a DMA finds under the ARM9's DTCM
u8 dsi_tsc(Ds &d, u8 v, u16 x, u16 y);           // a byte to and from the touch screen's chip
bool dsi_swi(Cpu &c, u32 n);                     // the BIOS calls a DS doesn't have. False: not one of them
// dsi_nand.cpp
void disk_make(Ds &d);                           // the internal memory, with the game in it
void disk_devices(Ds &d, u8 *to);                // the list of its drives that a game is given (0x400 bytes)
u16 sd_read16(Ds &d, int n, u32 o);
u32 sd_read32(Ds &d, int n, u32 o);
void sd_write16(Ds &d, int n, u32 o, u16 v, u16 mask);
void sd_write32(Ds &d, int n, u32 o, u32 v);
void sd_run(Ds &d);
void sd_ready(Ds &d);
void dsi_saves_open(Ds &d);
void dsi_saves_flush(Ds &d);
constexpr u32 k_dsi_font = 0x150000;             // the file of fonts the console keeps for its own games: ours (dsi_font.cpp), and its size
const std::vector<u8> &dsi_font();
bool dsi_font_sum(const u8 mark[128], u8 sum[20]);  // where its signature would be: whether it's ours, and what it stands for
extern const u8 k_disk_id[2][16];                // the chip's CID and CSD
// dsi_crypto.cpp
struct Sha1 {
    u32 h[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    void block(const u8 *p);
    static void whole(const u8 *p, size_t n, u8 to[20]);
};
void aes_expand(const u8 key[16], u8 round[176]);
void aes_block(const u8 round[176], u8 b[16]);
// The DSi's engine keeps a block's bytes the other way round. A counter and its key, on n bytes from the counter's start
void aes_ctr_dsi(const u8 key[16], const u8 iv[16], u8 *p, size_t n);
void dsi_scramble(const u8 x[16], const u8 y[16], u8 key[16]);  // the key two halves make
bool rsa_1024(const u8 key[128], const u8 in[128], u8 out[128]);  // in ^ 65537 mod key

}  // namespace ds
