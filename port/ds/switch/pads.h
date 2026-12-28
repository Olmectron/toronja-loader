// The controllers of two players at one console, as port/gba/switch/play.cpp gives them out: each has one of the console's, 1 and 2; the ones
// on the console itself are the first player's when there are fewer than two others. (With one player any controller plays: main.cpp.)
#pragma once
#include <switch.h>

#include <stdio.h>

namespace dspads {
constexpr int k_players = 2;

// A single Joy-Con on its side: what each of its buttons is, and which way its stick goes. The console gives them as they are on a Joy-Con
// upright: on its side the left one's top is to the left, the right one's to the right
inline u64 single(u64 b, bool left) {
    struct Is {
        u64 from, to;
    };
    static const Is k_left[] = {{HidNpadButton_Down, HidNpadButton_A}, {HidNpadButton_Left, HidNpadButton_B}, {HidNpadButton_Right, HidNpadButton_X},
                                {HidNpadButton_Up, HidNpadButton_Y}, {HidNpadButton_LeftSL, HidNpadButton_L}, {HidNpadButton_LeftSR, HidNpadButton_R},
                                {HidNpadButton_Minus, HidNpadButton_Plus}, {HidNpadButton_StickL, HidNpadButton_Minus},
                                {HidNpadButton_StickLRight, HidNpadButton_StickLUp}, {HidNpadButton_StickLUp, HidNpadButton_StickLLeft},
                                {HidNpadButton_StickLLeft, HidNpadButton_StickLDown}, {HidNpadButton_StickLDown, HidNpadButton_StickLRight}};
    static const Is k_right[] = {{HidNpadButton_X, HidNpadButton_A}, {HidNpadButton_A, HidNpadButton_B}, {HidNpadButton_Y, HidNpadButton_X},
                                 {HidNpadButton_B, HidNpadButton_Y}, {HidNpadButton_RightSL, HidNpadButton_L}, {HidNpadButton_RightSR, HidNpadButton_R},
                                 {HidNpadButton_Plus, HidNpadButton_Plus}, {HidNpadButton_StickR, HidNpadButton_Minus},
                                 {HidNpadButton_StickRLeft, HidNpadButton_StickLUp}, {HidNpadButton_StickRUp, HidNpadButton_StickLRight},
                                 {HidNpadButton_StickRRight, HidNpadButton_StickLDown}, {HidNpadButton_StickRDown, HidNpadButton_StickLLeft}};
    u64 out = 0;
    for (const Is &i : left ? k_left : k_right)
        if (b & i.from) out |= i.to;
    return out;
}

struct Given {  // what one player has pressed
    u64 held = 0;
    HidAnalogStickState left{}, right{};
};
struct Controllers {
    PadState p[k_players + 1];  // the players', and the console's own
    Controllers() {
        for (int i = 0; i < k_players; i++) padInitializeWithMask(&p[i], BITL(HidNpadIdType_No1 + i));
        padInitializeWithMask(&p[k_players], BITL(HidNpadIdType_Handheld));
    }
    void update() {
        for (PadState &x : p) padUpdate(&x);
    }
    int connected() const {
        int n = 0;
        for (const PadState &x : p) n += padIsConnected(&x);
        return n;
    }
    static void add(Given &g, const PadState &x) {
        const u64 b = padGetButtons(&x);
        const u32 style = padGetStyleSet(&x), one = style & (HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight);
        const bool both = style & (HidNpadStyleTag_NpadFullKey | HidNpadStyleTag_NpadHandheld | HidNpadStyleTag_NpadJoyDual);
        if (one && !both) return (void)(g.held |= single(b, one == HidNpadStyleTag_NpadJoyLeft));  // (its one stick is the D-pad)
        g.held |= b;
        const HidAnalogStickState l = padGetStickPos(&x, 0), r = padGetStickPos(&x, 1);
        if (l.x || l.y) g.left = l;
        if (r.x || r.y) g.right = r;
    }
    Given of(int k) const {
        Given g;
        int others = 0;
        for (int i = 0; i < k_players; i++) others += padIsConnected(&p[i]);
        const bool own = padIsConnected(&p[k_players]) && others < k_players;  // (the console's own is the first player's, if it is needed)
        if (own) return add(g, k ? p[k - 1] : p[k_players]), g;
        add(g, p[k]);
        if (!k) add(g, p[k_players]);
        return g;
    }
};
#ifndef TORONJA_DESKTOP
inline void ask() {  // the console's own screen for which controller each player has
    HidLaControllerSupportArg a;
    hidLaCreateControllerSupportArg(&a);
    a.hdr.player_count_min = 1, a.hdr.player_count_max = k_players;
    a.hdr.enable_take_over_connection = 1, a.hdr.enable_left_justify = 1, a.hdr.enable_permit_joy_dual = 1, a.hdr.enable_single_mode = 0;
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);  // (how that screen shows a single one)
    const Result rc = hidLaShowControllerSupport(nullptr, &a);
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Vertical);
    if (R_FAILED(rc)) fprintf(stderr, "[pads] the console's controllers screen: %x\n", rc);
}
#endif
}  // namespace dspads
