// What each button does: the console's own buttons, and the program's shortcuts, each by one button or several held together. Nothing of the
// Switch's here (pc/keys_test.cpp tries it).
#pragma once
#include "../common.h"

#include <array>

namespace gbx {

enum Action {
    DO_A, DO_B, DO_START, DO_SELECT, DO_L, DO_R, DO_UP, DO_DOWN, DO_LEFT, DO_RIGHT, DO_TURBO_A, DO_TURBO_B, k_game_actions,
    DO_MENU = k_game_actions, DO_FAST, DO_FAST_ON, DO_SAVE, DO_LOAD, DO_UNDO, DO_SLOT_UP, DO_SLOT_DOWN, DO_FILTER, DO_SIZE, DO_ASPECT, k_actions
};
struct ActionName {
    const char *key, *label;   // in the file; on the screen, after whose it is
    const char *usual;         // "ZR", "Plus+Minus", "Up, LUp"
};
extern const ActionName action_names[k_actions];

using Combos = std::array<std::vector<u32>, k_actions>;  // any of these, each a mask of buttons held together
Combos combos_usual();
bool combos_read(const std::string &text, std::vector<u32> &out);  // "Plus+Minus, L"; false: something in it isn't a button
std::string combos_text(const std::vector<u32> &c, bool file);     // file: as combos_read takes it; if not, for the screen
Combos combos_load(const std::string &path);
bool combos_save(const std::string &path, const Combos &c);
constexpr u32 k_buttons = 0x00ffffff;                              // the bits looked at: libnx's HidNpadButton, 0 to 23

// One player's buttons, a frame at a time. A button that is also part of a combination waits three frames for the others before it
// does its own; those of a combination that was made do nothing else until they are let go.
struct Keys {
    struct Out {
        u32 held = 0, pressed = 0;  // a bit for each Action
    };
    Out step(const Combos &c, u32 buttons);
    void rest(u32 buttons) { eaten = buttons; }  // (after a menu: what is held does nothing)

  private:
    u8 age[24] = {}, tap[24] = {};
    u32 eaten = 0, was = 0;
};

}  // namespace gbx
