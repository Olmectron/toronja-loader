// The console's sockets, for port/switch/localplay_switch.cpp (the local wireless and the network, as the 3DS games' local play uses them),
// and what to call this player there
#include "app.h"

#include "../../../third_party/3dsrecomp/runtime/localplay.h"

namespace localplay {
void set_mode(int mode);
}
static int state;  // 1: they are there, 2: they can't be
bool switch_sockets() {
    if (!state) {
        const Result rc = socketInitializeDefault();
        state = R_SUCCEEDED(rc) ? 1 : 2;
        if (state == 2) gbx::log("[link] no sockets (%x)\n", rc);
    }
    return state == 1;
}
void app::sockets_end() {
    if (state == 1) socketExit();
    state = 0;
}
std::string app::player_name() {
    u64 seed;
    u16 name[10];
    u8 mac[6];
    localplay::set_mode(2);  // (it tells the name of a console with a link only)
    localplay::identity(&seed, name, mac);
    std::string s;
    for (const u16 c : name) {
        if (!c) break;
        if (c < 0x80) s += (char)c;
        else if (c < 0x800) s += (char)(0xc0 | c >> 6), s += (char)(0x80 | (c & 63));
        else s += (char)(0xe0 | c >> 12), s += (char)(0x80 | (c >> 6 & 63)), s += (char)(0x80 | (c & 63));
    }
    s = ui::plain_name(s, 16);
    return s.empty() ? "Player" : s;
}
