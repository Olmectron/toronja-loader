// Game Boy, Game Boy Color and Game Boy Advance games on the console: what the two machines (gb.h, gba.h) share.
//
// A game's code is translated to the console's own (AArch64) before it starts: every function found in the card image, whole (rec*.cpp).
// What only shows while it runs (code a game copies to memory, or a jump the search did not foresee) is translated then, and the jumps
// are kept beside the game for the next start. An interpreter does the rest, and is what the translation is checked against.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

namespace gbx {

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t s8;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

void log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));  // the frontend's

template <class T> static inline T ld(const void *p) {
    T v;
    memcpy(&v, p, sizeof v);
    return v;
}
template <class T> static inline void st(void *p, T v) { memcpy(p, &v, sizeof v); }

// The buttons, as both machines are given them (the Game Boy has no L and R)
enum { K_A = 1, K_B = 2, K_SELECT = 4, K_START = 8, K_RIGHT = 16, K_LEFT = 32, K_UP = 64, K_DOWN = 128, K_R = 256, K_L = 512 };

extern bool rec_strict;  // translated code keeps every flag as the interpreter has it, to compare them

}  // namespace gbx
