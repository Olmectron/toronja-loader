// The screens' proportions, the menus' "Aspect ratio": the same row, names and order in the games of every console (the 3DS's: frontend_
// switch.cpp and launch_switch.cpp; the DS's: port/ds/switch/overlay.cpp; the Game Boys': port/gba/switch/play.cpp). First the console's own,
// which is the usual one; then 16:9 with more of the game at the sides; last, 16:9 with the picture stretched.
#pragma once

namespace aspect {

inline constexpr const char *k_row = "Aspect ratio";

// a 3DS game's
enum { ORIGINAL, WIDER, STRETCHED, k_3ds };
inline constexpr const char *k_3ds_names[k_3ds] = {"5:3 (original)", "16:9, wider view", "16:9, stretched"};
inline constexpr const char *k_3ds_patched = "16:9 (this game's patch)";  // (nothing to choose: its code is changed for good)
inline const char *about_3ds(int v) {
    return v == WIDER     ? "The top screen at 16:9, with more of the 3D scenes at the sides. An experiment: it can show glitches there, as a game leaves out what a "
                            "3DS wouldn't show. Menus and flat pictures are stretched a little. A game with a 16:9 patch uses it."
           : v == STRETCHED ? "The top screen at 16:9: the same picture, a little wider."
                            : "The top screen in its own shape. 16:9 fills a television or the console's screen, in every layout.";
}

// a DS game's
enum { DS_ORIGINAL, DS_WIDER_3D, DS_WIDER, DS_STRETCHED, k_ds };
inline constexpr const char *k_ds_names[k_ds] = {"4:3 (original)", "16:9, wider view (3D)", "16:9, wider view (3D and flat)", "16:9, stretched"};
inline const char *about_ds(int v) {
    return v == DS_WIDER_3D ? "More of the 3D scenes around the screens, wherever the layout has room. An experiment: at the edges a game can leave out what a DS wouldn't show."
           : v == DS_WIDER  ? "An experiment: a flat game's surroundings too, as it showed them before. What it hasn't shown yet is black, and who is out there isn't seen "
                              "until they come in."
           : v == DS_STRETCHED ? "The same picture, as wide as 16:9 where the layout has room beside a screen: Top only and Bottom only have the most."
                               : "The screens in their own shape. 16:9 uses the room a layout has beside them: Top only and Bottom only have the most.";
}

// a Game Boy's: 0, the wider views (how much is seen), and stretched
enum { GB_ORIGINAL, GB_WIDER, GB_WIDER_MOST = 5, GB_STRETCHED, GB_TELEVISION, k_gb };
inline constexpr const char *k_gb_names[k_gb] = {"",  // (gb_name)
                                                 "16:9, wider view", "16:9, wider view 320x180", "16:9, wider view 384x216", "16:9, wider view 480x270", "16:9, wider view 640x360",
                                                 "16:9, stretched", "4:3, stretched"};
inline const char *gb_name(int v, bool advance) { return v ? k_gb_names[v] : advance ? "3:2 (original)" : "10:9 (original)"; }
inline const char *about_gb(int v) {
    return v == 0 ? "The screen in its own shape."
           : v <= GB_WIDER_MOST ? "An experiment: the places already seen stay drawn around the game's screen. For games seen from above and the like. It can look wrong: what is "
                                  "outside is a guess, and enemies there aren't seen."
           : v == GB_STRETCHED ? "The same picture, wider: with Full height, all of the screen."
                               : "The same picture, in an old television's shape.";
}

}  // namespace aspect
