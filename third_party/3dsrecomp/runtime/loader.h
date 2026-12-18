#pragma once
#include <map>
#include <string>
#include <vector>

#include "rt.h"

// a file of the game's that lies inside another one, read as it is (an update's or an add-on content's RomFS in a decrypted .cia)
struct GamePart {
    std::string file;
    u64 at = 0, size = 0;
};

struct GameInfo {
    std::string dir, title;
    std::string name;  // display name: the SMDH's English short title, else the exheader title
    u64 program_id = 0;
    u32 text_addr = 0, text_size = 0, ro_addr = 0, ro_size = 0, data_addr = 0, data_size = 0, bss_size = 0;
    u32 stack_size = 0;
    int priority = 0x30;
    u32 system_mode = 0, app_memory = 0x04000000;  // the memory mode its header asks for, and the application memory that mode gives
    int region = -1;  // from the SMDH region lockout: 0 JPN, 1 USA, 2 EUR, 3 AUS, 4 CHN, 5 KOR, 6 TWN; -1 region free
    std::string code_patch;  // what came of the card's patch to the code (apply_code_patch), for the log
    std::string romfs_file;  // the RomFS inside another file (a .3ds read as it is) instead of <dir>/romfs.bin: set before load_game
    u64 romfs_at = 0, romfs_size = 0;
    std::map<std::string, GamePart> parts;  // "update_romfs.bin", "dlc_XXXXXXXX.romfs" -> where each one is, instead of in <dir>
    u32 regions = 0;  // all of its region lockout bits, as region numbers them (cfg.cpp tells the game one of them)
};
extern GameInfo g_game;

void load_game(const std::string &dir);
// Whether the word at addr, among the game's instructions, is a number with decimals that they load (vldr from the literal pool). Those
// are read from memory by the recompiled code too, so a change to one works; the rest of the instructions are compiled into the program.
bool code_number(u32 addr);
std::string smdh_title(const std::string &path);  // an SMDH's English (else Japanese) short title, as UTF-8
std::vector<u32> smdh_icon(const std::string &path);  // its 48x48 icon as RGBA (empty without one)
u32 smdh_regions(const std::string &path);  // its region lockout bits (0 JPN ... 6 TWN), 0 without any (before load_game too)
void update_shared_page_time();
