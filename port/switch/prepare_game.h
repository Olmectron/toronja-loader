// A game's first start in the NRO with no game inside: its code translated here, on the console (port/translator), to the file that every
// later start loads. docs/universal-nro.md
#pragma once
#include <atomic>
#include <string>

#include "../direct/title.h"

namespace prepare_game {

// Writes <its folder>/code.nxm. False with the reason in `why`. progress: 0 to 100, for who shows it
bool run(const direct::Title &t, std::atomic<int> &progress, std::string &why);

}  // namespace prepare_game
