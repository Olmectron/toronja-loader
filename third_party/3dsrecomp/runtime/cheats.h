// Cheat codes, and a search of the game's memory for a value (to make one): cheats.cpp. Platform independent.
#pragma once
#include <string>
#include <vector>

#include "cpu.h"

namespace cheats {
// Where the codes are and where the ones turned on are remembered. codes: files tried in turn, the first that is there read. Before
// the game runs.
void open(const std::vector<std::string> &codes, const std::string &state);
void set_enabled(bool on);  // all of them (the player's "Cheats" option); each keeps its own choice
bool enabled();
void tick(u32 buttons);  // once a VBlank: the codes that are on, done. buttons: the 3DS's, as the game reads them

int count();
std::string name(int i);
bool on(int i);
void set(int i, bool on);  // (written to the state file by save)
// Why a code can't work here, or nullptr: it changes the game's code, which is compiled into the program, or has lines that aren't codes
const char *problem(int i);
void save();

// ---- the search
enum Type { T_U8, T_U16, T_U32, T_FLOAT, T_COUNT };
enum Keep { K_EQUAL, K_CHANGED, K_SAME, K_MORE, K_LESS, K_COUNT };  // equal to a value; against the last search: changed, the same, more, less
bool parse(Type t, const std::string &s, u32 *bits);  // a number as typed (decimal, 0x hexadecimal, a float's) as the bits searched for
std::string show(Type t, u32 bits);
// A new search: every place of the game's memory (its data and heaps), or the ones that hold *value. false: no memory for it
bool search_begin(Type t, const u32 *value);
bool search_keep(Keep k, u32 value);  // the places that still fit (value: K_EQUAL's); the rest dropped
void search_end();                    // its memory back
bool searching();
Type search_type();
u64 found();                              // how many places
std::vector<u32> places(size_t most);     // the first of them, by address
u32 read(Type t, u32 addr);
void write(Type t, u32 addr, u32 bits);
bool held(u32 addr);                        // kept at its value each VBlank
void hold(Type t, u32 addr, u32 bits, bool on);
bool keep_as_cheat(Type t, u32 addr, u32 bits);  // written to the codes' file as a cheat of its own, on
}  // namespace cheats
