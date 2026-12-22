// The player's own controls: which of the console's buttons gives each of the 3DS's, and the button combinations that do something
// of ours (the menu's Controls; launch_switch.cpp keeps both in the game's file of options). Plain numbers, nothing of libnx's:
// frontend_switch.cpp turns the pad's bits into these and back.
#pragma once
#include <cstdio>
#include <cstdlib>
#include <string>

namespace controls {

// the console's buttons, a bit each, in this order; the first fourteen are the 3DS's too (Plus its Start, Minus its Select)
enum Button { A, B, X, Y, UP, DOWN, LEFT, RIGHT, L, R, PLUS, MINUS, ZL, ZR, L3, R3, BUTTONS };
constexpr int GAME_BUTTONS = 14;
inline const char *button_name(int b) {
    static const char *const k[BUTTONS] = {"A", "B", "X", "Y", "Up", "Down", "Left", "Right", "L", "R", "+", "-", "ZL", "ZR", "Left stick click", "Right stick click"};
    return b >= 0 && b < BUTTONS ? k[b] : "?";
}
inline const char *game_button_name(int b) { return b == PLUS ? "Start" : b == MINUS ? "Select" : button_name(b); }

// For each of the 3DS's buttons, the console's that gives it. Always a different one each: giving one a button another has makes the
// two change places, so no button of the game is ever left without one.
struct Map {
    unsigned char from[GAME_BUTTONS] = {A, B, X, Y, UP, DOWN, LEFT, RIGHT, L, R, PLUS, MINUS, ZL, ZR};
    void give(int game, int button) {
        for (unsigned char &f : from)
            if (f == button) f = from[game];
        from[game] = (unsigned char)button;
    }
    void step(int game, int by) { give(game, (from[game] + by + BUTTONS) % BUTTONS); }
    bool uses(int button) const {
        for (unsigned char f : from)
            if (f == button) return true;
        return false;
    }
    bool changed() const {
        for (int i = 0; i < GAME_BUTTONS; i++)
            if (from[i] != i) return true;
        return false;
    }
    unsigned apply(unsigned held) const {
        unsigned out = 0;
        for (int i = 0; i < GAME_BUTTONS; i++)
            if (held >> from[i] & 1) out |= 1u << i;
        return out;
    }
    std::string text() const {
        std::string s;
        for (unsigned char f : from) s += (s.empty() ? "" : ",") + std::to_string((int)f);
        return s;
    }
    // false, and nothing changed, for anything but fourteen different buttons
    bool read(const char *p) {
        Map m;
        unsigned seen = 0;
        for (int i = 0; i < GAME_BUTTONS; i++) {
            char *end;
            const long v = strtol(p, &end, 10);
            if (end == p || v < 0 || v >= BUTTONS || (seen >> v & 1) || *end != (i + 1 < GAME_BUTTONS ? ',' : '\0')) return false;
            seen |= 1u << v, m.from[i] = (unsigned char)v, p = end + 1;
        }
        *this = m;
        return true;
    }
};

// Combinations: a button, or several held together, 0 for none. What is in one is taken from the game while it is held, so a button alone
// is the game's no more. Not + with -, the menu's own, nor either of them alone, which are waited for to tell that
enum Action { NEXT_LAYOUT, SWAP_SCREENS, LID, POINTER, MENU, ACTIONS };
inline bool combo_ok(unsigned held) {
    constexpr unsigned pm = 1u << PLUS | 1u << MINUS;
    return held && !(held >> BUTTONS) && (held & pm) != pm && (held & ~pm);
}
inline std::string combo_name(unsigned held) {
    std::string s;
    for (int i = 0; i < BUTTONS; i++)
        if (held >> i & 1) s += (s.empty() ? "" : " + ") + std::string(i == L3 ? "L3" : i == R3 ? "R3" : button_name(i));
    return s;
}
struct Combos {
    unsigned held[ACTIONS] = {};
    void set(int action, unsigned buttons) {  // (one combination does one thing)
        for (unsigned &h : held)
            if (h == buttons) h = 0;
        held[action] = buttons;
    }
    std::string text() const {
        std::string s;
        for (unsigned h : held) s += (s.empty() ? "" : ",") + std::to_string(h);
        return s;
    }
    void read(const char *p) {
        for (unsigned &h : held) {
            char *end;
            const unsigned long v = strtoul(p, &end, 10);
            if (end == p) return;
            h = v < 1u << BUTTONS && combo_ok((unsigned)v) ? (unsigned)v : 0;
            if (*end != ',') return;
            p = end + 1;
        }
    }
};
// Told the buttons held at each tick: the action whose combination was just completed (-1: none), and in `held` the buttons left for
// the game, without those of a combination until each is let go
struct ComboState {
    unsigned before = 0, taken = 0;
    int tick(const Combos &c, unsigned &held) {
        int done = -1;
        for (int i = 0; i < ACTIONS; i++) {
            const unsigned h = c.held[i];
            if (h && (held & h) == h && (before & h) != h && (done < 0 || __builtin_popcount(h) > __builtin_popcount(c.held[done]))) done = i;
        }
        before = held;
        if (done >= 0) taken |= c.held[done];
        taken &= held;
        held &= ~taken;
        return done;
    }
};

}  // namespace controls
