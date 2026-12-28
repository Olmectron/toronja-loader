// The second DS at a console (core.h): made beside the first, whose game goes on, and put away again. The same card, another save, another
// name and address for the wireless, and the same time.
#pragma once
#include "core.h"

namespace ds {
constexpr size_t k_second_bytes = 128u << 20;  // (what another DS takes: its memory, the maps of it, and its translated code)
// save: the second's own file. One that isn't there yet begins as a copy of what the first has saved.
// Null: there is no memory for another. The first one's room or place in another console's, if it has any, is over
Ds *second_open(Ds &first, const std::string &save);
void second_close(Ds *second);  // (none of its threads running) saved, and everything it had given back
void seats_begin();  // before a picture of both, by the one that starts them
// One picture of a DS, on whichever thread runs it: the others wait for its wireless only meanwhile
void seat_frame(int seat, Ds &d);
}  // namespace ds
