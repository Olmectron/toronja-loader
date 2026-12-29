// launch_switch.cpp: the screen before the game starts, and each game's own options (sdmc:/3ds-nx/launch/<game>.txt)
#pragma once
#include "controls_switch.h"
#include "layouts_switch.h"

namespace launch {
// Every option the two menus show (this screen and the in-game one) is the game's own, kept in sdmc:/3ds-nx/launch/<game>.txt. A key a
// game's file doesn't have yet starts from switch.txt's value (what every game started with before), else from defaults().
struct Options {
    int res_handheld, res_docked, layout;
    bool show_fps;
    bool soft;  // renderer = soft: the software rasterizer. Changed only where it is one of the renderers shown (Switch 2)
    // "precise" on vertex positions (gl_backend.cpp's dk_precise): in, the game's own choice (its render.txt); out, the one to use
    int precise;  // 0 off, 1 on, 2 exact another way (render.txt only)
    int precise_choice;  // the player's: -1 the game's own, 0 off, 1 on (the in-game menu's Advanced; takes effect at the next start)
    bool gpu_effects;    // frame copies into textures on the GPU (gl_backend.cpp's gl_set_effects); off: through memory, slower, exact
    int gpu_vs;          // vertex programs: 1 on the GPU, 0 on the CPU (2: on the GPU, each checked once: switch.txt only)
    bool shader_bar;     // a bar at the bottom while shaders are made during the game
    // readings under the frame rate while the game plays (the in-game menu's Advanced): the resolution; the clocks and their load.
    // (The clock_* keys of 2026-12-08, the console's clocks for this game, are not read: nothing here changes a clock.)
    bool show_res, show_stats;
    int log_level;  // the log: 0 crashes only, 1 normal, 2 detailed (rt.h's rt_log_set_level; the in-game menu's Advanced)
    unsigned r3_layouts;  // the screen layouts R3 goes through, a bit each (frontend_switch.cpp's layouts); never 0
    // The game's language (3DS numbers: 0 Japanese, 1 English, ... 11 Chinese (traditional)); -1 the console's. language_known: this
    // file has it (else the game's settings.ini says, as before this screen had it). in: languages, the ones the game's regions have (a
    // bit each), and console_language, the console's own as a 3DS number (-1 none)
    int language;
    bool language_known;
    unsigned languages;
    int console_language;
    // The save slot (1-9; runtime's kernel::g_save_slot), chosen only here, before the game starts. in: slots_used, the slots with a
    // save (bit n for slot n)
    int save_slot;
    unsigned slots_used;
    // The 3DS's local wireless play with other consoles (localplay_switch.cpp): 0 off, 1 the console's own local wireless, 2 consoles
    // on the same network. Read when the game starts.
    int local_play;
    // The top screen drawn once a frame when the game draws it for each eye (gsp.cpp's one eye): 0 as the game does, 1 one eye.
    int one_eye;
    // What a click of each stick does while playing: 0 nothing, 1 the pointer for the bottom screen on and off, 2 the next screen
    // layout, 3 the menu, 4 the screens changed over, 5 the 3DS's lid closed or opened. And the stick that moves the pointer while it
    // is on: 0 the right one, 1 the left one.
    int l3_action, r3_action, pointer_stick;
    controls::Map buttons;    // the console's button that gives each of the 3DS's
    controls::Combos combos;  // the buttons held together that do each of controls::Action
    bool sleep_lid = true;     // the console put to sleep is the 3DS's lid closed: sleep_switch.h
    layouts::Overlay overlay;  // the Overlay layout's small screen
    // The threads of the 3DS's second core run beside the first's, as on a 3DS (kernel.cpp's beside): -1 the game's own choice, 0 off,
    // 1 on. Applies at once. in: second_core_game, the game's own choice (its render.txt).
    int second_core;
    bool second_core_game;
    // How long the game's RomFS reads take (fs.cpp's fast loads): 0 as on a 3DS, 1 twice as fast, 2 four times, 3 only the least a
    // read takes. Applies at once.
    int fast_loads;
    // The console the game is told it runs on: 0 a 3DS, 1 a New 3DS (a game that only reads the second stick there then does; it may
    // also turn its New 3DS extras on). Read when the game starts.
    int new_3ds;
    // What the screen before the game shows: 0 the game's 3D banner, moving (the game's icon when it has none), 1 the game's icon.
    // Either way the banner's jingle plays.
    int start_view;
    // 60 fps: a game at a steady 30 gets a frame halfway between each two of its own (gl_backend.cpp's fps60). Off unless chosen.
    // 2: a 60 fps game's drops are filled too (always one frame later). 3 (Switch 2): up to 120 a second where the display has them.
    // 4: a 30 fps game's drops filled, up to 30 and no more. 5: 30 pictures a second whatever the game makes, as many in between as it takes.
    int fps60;
    int fsr;      // the screens enlarged by FSR 1 (gl_backend.cpp's gl_set_fsr): 0 off, 1 on, 2 on and sharper, 3 the lighter one
    std::string filter;  // the screens drawn through a filter (port/filters): its file's name, "" none
    int dyn_res;  // dynamic resolution (gl_backend.cpp's dyn_step): 0 off, 1 down to 75% of the resolution chosen, 2 down to 50%
    int output;   // the lines of the picture sent to a television (gl_backend.cpp's output_size): 0 the television's own, or 720, 1080, 1440, 2160
    int aspect;   // the top screen's proportions (aspect.h): 0 5:3, 1 16:9 with a wider view, 2 16:9 stretched
    int aspect_bottom;  // and the bottom one's, from 4:3
    bool cheats;  // the cheats the player turned on are done (cheats.cpp); false: none is, and each keeps its choice
};
// The start_view of a game that never chose: the builder's choice for this game (build_switch.py --start-view; frontend_switch.cpp
// has it, the one file compiled for each game)
extern int default_start_view;
// The fps60 of a game that never chose: the builder's choice (build_switch.py --fps60), off unless asked for
extern int default_fps60;  // (a mode: Options::fps60)
extern int default_fsr;    // (Options::fsr)
extern int default_fast_loads;  // Options::fast_loads for a game whose file doesn't say: the builder's choice (--fast-loads)
// The in-between frames' modes (Options::fps60) as both menus show them: in this order, with these names and texts
#ifdef __SWITCH2__
inline constexpr int k_fps60_order[] = {0, 4, 5, 1, 2, 3};
#else
inline constexpr int k_fps60_order[] = {0, 4, 5, 1, 2};  // (a display at 120 Hz is the Switch 2's)
#endif
inline bool fps60_mode(int v) {
    for (int m : k_fps60_order)
        if (m == v) return true;
    return false;
}
inline int fps60_step(int mode, int step) {  // the mode after it (step 1) or before it (-1)
    constexpr int n = (int)(sizeof k_fps60_order / sizeof *k_fps60_order);
    int at = 0;
    for (int i = 0; i < n; i++)
        if (k_fps60_order[i] == mode) at = i;
    return k_fps60_order[(at + step % n + n) % n];
}
inline const char *fps60_name(int mode) {
    switch (mode) {
    case 1: return "60 fps, from 30";
    case 2: return "60 fps, drops filled";
    case 3: return "Up to 120 fps";
    case 4: return "30 fps, drops filled";
    case 5: return "30 fps, forced";
    default: return "Off";
    }
}
inline const char *fps60_about(int mode) {
    switch (mode) {
    case 1:
        return "For a game that runs at 30: while it holds them, a frame halfway between each two of its own is shown, 60 a second. The "
               "picture comes one frame later and the GPU draws the top screen twice.";
    case 2:
        return "For a game that runs at 60 and misses some: each gap gets a frame halfway. A game at a steady 30 is shown at 60 too. The "
               "picture is always 17 ms later. It stops where the console itself is what falls behind.";
    case 3: return "Frames in between up to 120 a second, where the console's screen runs at 120 Hz (handheld). At 60 Hz it is \"60 fps, drops filled\".";
    case 4:
        return "For a game that runs at 30 and misses some: each gap gets a frame in between, up to 30 and no more. The picture is 33 ms "
               "later. It stops where the console itself is what falls behind.";
    case 5:
        return "30 pictures a second whatever the game makes, down to about 8: up to three made frames for each of its own, even where the "
               "console is at its limit, which can slow the game more. The game's own speed doesn't change, and buttons feel later.";
    default: return "Each frame as the game shows it. The other choices make frames in between, their models moved part of the way, up to 30 or 60 a second.";
    }
}
inline constexpr const char *k_fps60_warning = "Made frames can show graphical glitches: flicker, or parts out of place.";
const char *filter_about(const std::string &file);  // the filter's row, in both menus (Options::filter; one string, the last asked for)
std::string filter_warning(const std::string &file);  // "" for one that doesn't make a game slower
// FSR 1's choices (Options::fsr) as both menus show them, the cheapest first
inline constexpr int k_fsr_order[] = {0, 3, 1, 2};
inline int fsr_step(int mode, int step) {
    int at = 0;
    for (int i = 0; i < 4; i++)
        if (k_fsr_order[i] == mode) at = i;
    return k_fsr_order[(at + step % 4 + 4) % 4];
}
inline const char *fsr_name(int mode) { return mode == 3 ? "Light" : mode == 1 ? "Full" : mode == 2 ? "Full, sharper" : "Off"; }
inline const char *fsr_about(int mode) {
    switch (mode) {
    case 3:
        return "A lighter form of AMD's FidelityFX Super Resolution 1, in one pass that works only where there are edges: close to the full one "
               "for a good part less of the GPU's time. The one to try first on a Switch 1.";
    case 1:
    case 2:
        return "AMD's FidelityFX Super Resolution 1 whole: the screens are enlarged with their edges kept clean, then sharpened. It costs the "
               "GPU time at each frame: if the game slows down, choose Light or a resolution a step lower.";
    default: return "The screens are enlarged as they are. The other choices keep their edges clean with AMD's FidelityFX Super Resolution 1.";
    }
}
// The highest resolution a game can be drawn at, times the 3DS's: at 9 the top screen alone is a 4K picture's whole height
#if defined(__SWITCH2__) || defined(TORONJA_DESKTOP)
constexpr int k_res_most = 9;
#else
constexpr int k_res_most = 5;
#endif
// The picture to the television (Options::output, output_size.h)
inline const char *output_about(int lines) {
#ifdef TORONJA_DESKTOP
    return lines ? "The picture is made with these lines, and shown at the window's size." : "The picture has the window's own pixels.";
#endif
    return lines ? "The size of the picture sent to the television, docked. Fewer lines cost the GPU less; more than the television has only make it "
                   "smoother. It isn't the resolution the game is drawn at, which is the one above."
                 : "The picture sent out has the television's own size (up to "
#ifdef __SWITCH2__
                   "4K"
#else
                   "1080p"
#endif
                   "), so a resolution above that fills it shows whole. In handheld play it is always the console's screen's.";
}
// The dynamic resolution's choices (Options::dyn_res) as both menus show them
inline const char *dyn_res_name(int mode) { return mode == 1 ? "Down to 75%" : mode == 2 ? "Down to 50%" : "Off"; }
inline const char *dyn_res_about(int mode) {
    return mode ? "The resolution above is kept while the GPU can. Where it can't, only the top screen's 3D scene is drawn at less, in small steps "
                  "down to this much of it, and it goes back up by itself. Not used together with frames in between."
                : "Always the resolution above, even where the GPU can't keep up. The other choices lower the top screen's 3D scene there, a little "
                  "at a time, so that the game keeps its speed.";
}
// the options of a game that never changed one: what "Restore default options" sets
Options defaults();
enum class Result {
    Start,  // start the game in this NRO
    Leave,  // another renderer's NRO was chosen: end, and the Homebrew loader starts it
    Quit,   // B: back to the Homebrew menu without starting
};
// game: the game's short name (RECOMP_GAME_NAME), for its file of options. game_dir: its files' folder (the banner and the icon). o: in, switch.txt's (for keys the game's file lacks) with the
// game's own precise; out, the game's.
Result run(const char *game, const char *game_dir, Options &o, int argc, char **argv);
// the game's options into its file (the in-game menu's changes). reset_screen: the renderer and "show this screen" back to their
// defaults too (Restore default options)
void save_options(const char *game, const Options &o, bool reset_screen = false);
}  // namespace launch
