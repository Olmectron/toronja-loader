// Cross-service hooks.
#pragma once
#include <atomic>
#include <array>
#include <vector>

#include "../kernel.h"
#include "languages.h"

namespace kernel {
// The host console's own Miis (the Wii U's accounts: frontend_wiiu.cpp), as 0x60-byte store data, filled before the services start.
// Games see them in Mii Maker's database (fs.cpp), as the player's Mii (frd:u) and in the Mii Selector (apt.cpp).
extern std::vector<std::array<u8, 0x60>> g_host_miis;
extern int g_host_my_mii;  // the current account's, or -1
bool mii_3ds(const std::array<u8, 0x60> &host, std::array<u8, 0x60> &out);  // false: not a usable Mii
const std::vector<std::array<u8, 0x60>> &console_miis(int *mine);  // the ones a game can take, each once; mine: the current account's number among them, or -1
int mii_maker_place(u32 n);            // where the nth of console_miis() lies in the game's Mii Maker database (fs.cpp), or -1: no place was free
std::array<u8, 0x60> player_mii();     // the current account's Mii, or a stand-in "Player" when it has no usable one
u16 mii_crc16(const u8 *p, size_t n);  // CRC-16/XMODEM, as Mii data and Mii Maker's database use
void register_apt();
void register_fs();
void register_cfg();
void register_gsp();
void register_hid();
void register_dsp();
void register_misc();
void register_ro();
bool register_dlp_link();  // uds.cpp: dlp:SRVR and dlp:FKCL over that link (call after make_uds_link); false with no link
std::shared_ptr<Service> make_uds_link();  // uds.cpp: nwm::UDS over the host's link to other consoles; null with no link
bool ro_has_modules();  // whether ldr:ro maps a static or dynamic module where the game says

std::shared_ptr<SharedMem> load_shared_font();
// a file of a system archive (system_archives/<title id>.romfs), empty if missing
std::vector<u8> system_archive_file(u64 tid, const std::string &path);
// a file of the game's RomFS by path ("/LayoutData/x.szs"), empty if missing
std::vector<u8> romfs_file(const std::string &path);
void apt_notify(u32 signal);
void lid_set(bool closed);  // (host thread, lock not held) the 3DS's lid, as the game is told of it: apt.cpp
bool lid_closed();          // (any thread)
int play_coins();           // (host thread) the 3DS's Play Coins, which every game shares: fs.cpp
bool set_play_coins(int n);  // false: the file can't be written now

// cfg (languages.h has the rule)
extern int g_system_language;  // the console's own language: the frontend sets it before the game starts (-1: none)
u32 cfg_languages();           // the languages the game's regions have, a bit each
int cfg_language();            // the one the game is told, the same all run

// gsp
struct FramebufferInfo {
    u32 addr_left, addr_right, stride, format;
    bool valid;
};
FramebufferInfo gsp_framebuffer(int screen);  // what the LCD shows (any thread)
void gsp_vblank();                             // (host thread, lock not held) VBlank interrupts
bool gsp_frame_late(bool *works);              // (the same thread, before it) a game of 60 frames whose next one isn't done; works: it is at it
bool ro_code_at(u32 addr);                     // (any thread) is this address in a CRO module's slot (ldr:ro)
u32 gsp_swaps(int screen);                     // (any thread) the VBlanks at which that screen changed buffer, so far
void gsp_process_gx();                         // (GPU/host thread) run queued GX commands
// The console the game is told it runs on: a New 3DS (its own C-stick and ZL/ZR through ir:rst) or, the default, an old one.
// Set before the game starts; apt, cfg and ptm answer from it. A game may turn its New 3DS extras on with it.
void set_new_3ds(bool on);
bool new_3ds();
int gsp_eye_of(u32 out_paddr, u32 size);      // (any thread) a transfer's output to the top screen: 1 the buffer shown, 2 one never shown, 0 not known yet
void gsp_set_one_eye(bool on);                 // the top screen's second (right eye) pass left undrawn: see gsp.cpp
void fs_set_fast_loads(int level);             // RomFS reads: 0 as long as on a 3DS, 1 and 2 faster, 3 the least: see fs.cpp
void fs_romfs_stats(u64 &bytes, u64 &waited_ns);  // RomFS bytes read, and the time reads were held to a 3DS's pace, since the start
extern volatile bool gx_hold;                  // while set, gsp_process_gx leaves the rest of the queue for later
void gsp_cpu_wrote(u32 vaddr, u32 size);       // a service wrote guest memory the GPU may read
void gsp_cache_op(u32 vaddr, u32 size, bool cpu_will_read);  // the game flushed or invalidated its cache, by any of the calls that do that
void register_y2r();
void register_cam();
bool gsp_gx_pending();
void gsp_describe();
int gsp_pace();                                // (the same thread as gsp_vblank) the last VBlank: 0 not a game of 60 frames, 1 it had a new picture, 2 none
extern std::atomic<bool> gx_break;             // the GPU's thread stops before the next command, for the frontend to use it (it says when to go on)
struct GxStats { u64 cmdlists, gpu_ns, transfers; };
extern GxStats gx_stats;
// hid
void hid_update(u32 buttons, s16 cx, s16 cy, bool touch, u16 tx, u16 ty);  // (host thread, lock not held)
u32 hid_buttons();  // the buttons the game last got
void hid_motion(const s16 *accel, const s16 *gyro);                        // (the thread that calls hid_update) x, y, z in the 3DS's units
// ir (misc.cpp): the Circle Pad Pro a New 3DS answers with, from the host's second stick (-1..1, up positive) and ZL, ZR, R
void hid_extra_pad(float x, float y, bool zl, bool zr, bool r);  // (host thread)
void hid_extra_pad_live(u32 buttons);  // keep scripted extra-pad holds separate from physical refreshes
bool extra_pad_connected();  // a game is reading it: ZL and ZR are its own then, not L and R as well
// dsp
void dsp_tick();  // (host thread, lock not held) one audio frame, played whether or not the game has come for the last one shortly
}
// The host's microphone, for mic:u (lock held). misc.cpp has weak defaults that give silence.
void mic_host_start();
void mic_host_stop();
void mic_host_read(s16 *out, u32 n, u32 rate);  // the latest n samples, at this rate
