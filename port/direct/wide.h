// 16:9 for the top screen: the patches that make a game's own camera wider, as the build tool has them (tools/switch/wide.py), put
// into the game's code while it is prepared. Each goes only into the code it was made for.
#pragma once
#include <vector>

#include "dump.h"

namespace direct {

bool wide_known(u64 title_id);  // there is a patch for this game (for some version of it)
struct WideChange {
    u32 at, was, now;  // an address of the game, the word the game has there and the patch's
};
// The patch that fits this code: its words. False when none does. `live`: it can be turned on and off while the game runs (its words
// are numbers the game reads, or instructions the translator can make both ways): the code is then left as it is, and the words are
// written in memory when a 16:9 layout is chosen. Else it is put into `code` here, for good
bool wide_patch(u64 title_id, Bytes &code, std::vector<WideChange> &words, bool &live);

}  // namespace direct
