// The buttons' rules (switch/hotkeys.cpp), tried on the PC: g++ -std=c++20 pc/keys_test.cpp switch/hotkeys.cpp
#include "../switch/hotkeys.h"

#include <stdio.h>
#include <stdlib.h>

using namespace gbx;
static int bad;
static void is(bool ok, const char *what) {
    if (!ok) bad++, printf("WRONG: %s\n", what);
}
int main() {
    enum : u32 { A = 1, STICK = 1 << 4, ZL = 1 << 8, ZR = 1 << 9, PLUS = 1 << 10, MINUS = 1 << 11, UP = 1 << 13, LUP = 1 << 17 };
    const Combos c = combos_usual();
    auto bit = [](int a) { return 1u << a; };
    Keys k;
    is(k.step(c, A).held == bit(DO_A), "A at once");
    is(k.step(c, 0).held == 0, "and let go");
    is(k.step(c, UP).held == bit(DO_UP) && k.step(c, LUP).held == bit(DO_UP), "two ways");
    k.step(c, 0);
    // a lone +: late, then held
    for (int i = 0; i < 3; i++) is(k.step(c, PLUS).held == 0, "+ waits");
    is(k.step(c, PLUS).pressed == bit(DO_START) && k.step(c, PLUS).held == bit(DO_START), "then it is START");
    is(k.step(c, 0).held == 0, "until let go");
    // a short one
    k.step(c, PLUS), k.step(c, PLUS);
    int n = 0;
    for (int i = 0; i < 10; i++) n += k.step(c, 0).held == bit(DO_START);
    is(n == 4, "a short + is a short START");
    // both, a frame apart
    is(k.step(c, PLUS).held == 0, "+ first");
    is(k.step(c, PLUS | MINUS).pressed == bit(DO_MENU), "the menu");
    is(k.step(c, MINUS).held == 0 && k.step(c, MINUS).held == 0 && k.step(c, MINUS).held == 0 && k.step(c, MINUS).held == 0 && k.step(c, 0).held == 0 && k.step(c, 0).held == 0, "and nothing after");
    // one button in two: its own, and the other's
    is(k.step(c, STICK | ZR).pressed == bit(DO_SAVE) && k.step(c, STICK | ZR).pressed == 0, "save once");
    is(k.step(c, STICK).held == 0, "nothing");
    is(k.step(c, STICK | ZL).pressed == bit(DO_LOAD), "the stick kept, then load");
    k.step(c, 0);
    for (int i = 0; i < 3; i++) k.step(c, ZR);
    is(k.step(c, ZR).held == bit(DO_FAST), "ZR alone");
    k.step(c, 0);
    // a longer one hides the one inside it
    Combos d = c;
    combos_read("Plus+Minus+A", d[DO_SIZE]);
    is(k.step(d, PLUS | MINUS | A).held == bit(DO_SIZE), "the longer one only");
    k.step(d, 0);
    k.rest(A);
    is(k.step(c, A).held == 0 && k.step(c, 0).held == 0 && k.step(c, A).held == bit(DO_A), "after a menu");
    // the file
    std::vector<u32> v;
    is(!combos_read("Plus+Nothing", v), "a wrong name");
    is(combos_read(" zr , plus + minus", v) && v.size() == 2 && v[0] == ZR && v[1] == (PLUS | MINUS), "read");
    d[DO_FAST] = v, d[DO_L].clear();
    const char *t = "keys_test.txt";
    is(combos_save(t, d) && combos_load(t) == d, "written and read again");
    remove(t);
    printf("%s; %s\n", bad ? "bad" : "all right", combos_text(v, false).c_str());
    return bad;
}
