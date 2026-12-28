// The picture's filters: the same list as in 3DS and DS games (port/filters/filters.h). Three plain ones, which the presenter's own shader
// does; the program's ten, compiled by the build; and those of the card's folder, compiled here the first time each is chosen
#pragma once
#include <switch.h>

#include "../../filters/filters.h"

namespace gbxdk {
struct Code {
    const u8 *dksh = nullptr;  // none: a plain one, or not compiled
    u32 size = 0;
    bool tried = false;
};
const Code &filter_code(int at);
bool filter_waits(int at);  // it has to be compiled first
bool filter_ready(int at);  // compiled now, if it wasn't. False: it can't be
}  // namespace gbxdk
