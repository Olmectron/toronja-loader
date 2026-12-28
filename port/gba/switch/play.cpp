// A game being played: its frames, the menu over it, others linked to it
#include "../cable.h"
#include "../rec.h"
#include "../session.h"
#include "../../switch/picture.h"
#include "app.h"
#include "audio.h"
#include "filters.h"
#include "readings.h"

#include <stdio.h>
#include <sys/stat.h>
#include <time.h>

namespace app {
namespace {

// ---------------------------------------------------------------- how the console leans, for the cartridge that feels it
// (as it was held when the game was opened: level; the right stick leans it too)
struct Tilt {
    HidSixAxisSensorHandle h[4];
    bool on = false;
    float x0 = 0, y0 = 0;
    int seen = 0;
    void open() {
        hidGetSixAxisSensorHandles(&h[0], 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
        hidGetSixAxisSensorHandles(&h[1], 1, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey);
        hidGetSixAxisSensorHandles(&h[2], 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual);
        for (auto &s : h) hidStartSixAxisSensor(s);
        on = true;
    }
    void close() {
        if (on)
            for (auto &s : h) hidStopSixAxisSensor(s);
        on = false;
    }
    void read(float *x, float *y) {
        const u32 style = padGetStyleSet(&pad);
        const int i = style & HidNpadStyleTag_NpadHandheld ? 0 : style & HidNpadStyleTag_NpadFullKey ? 1 : 3;  // (the right Joy-Con of two)
        HidSixAxisSensorState s = {};
        *x = *y = 0;
        if (hidGetSixAxisSensorStates(h[i], &s, 1) && (s.acceleration.x || s.acceleration.y || s.acceleration.z)) {
            if (seen < 30) x0 = s.acceleration.x, y0 = s.acceleration.y, seen++;
            *x = s.acceleration.x - x0, *y = s.acceleration.y - y0;
        }
        const HidAnalogStickState st = padGetStickPos(&pad, 1);
        if (abs(st.x) > 4000 || abs(st.y) > 4000) *x = st.x / 32768.0f, *y = st.y / 32768.0f;
    }
};

// ---------------------------------------------------------------- the players' controllers
// A single Joy-Con: what each of its buttons is, and which way its stick goes, as it is held. The console gives them as they are on a Joy-Con
// upright, whichever way it lies: sideways the left one's top is to the left, the right one's to the right (a player found the stick unturned)
u64 single(u64 b, bool left, bool upright) {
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
    // (upright: one shoulder has both of them, and SL and SR are at the side)
    static const Is k_left_up[] = {{HidNpadButton_Right, HidNpadButton_A}, {HidNpadButton_Down, HidNpadButton_B}, {HidNpadButton_Up, HidNpadButton_X}, {HidNpadButton_Left, HidNpadButton_Y},
                                   {HidNpadButton_L | HidNpadButton_LeftSL, HidNpadButton_L}, {HidNpadButton_ZL | HidNpadButton_LeftSR, HidNpadButton_R},
                                   {HidNpadButton_Minus, HidNpadButton_Plus}, {HidNpadButton_StickL, HidNpadButton_Minus},
                                   {HidNpadButton_StickLLeft, HidNpadButton_StickLLeft}, {HidNpadButton_StickLUp, HidNpadButton_StickLUp},
                                   {HidNpadButton_StickLRight, HidNpadButton_StickLRight}, {HidNpadButton_StickLDown, HidNpadButton_StickLDown}};
    static const Is k_right_up[] = {{HidNpadButton_A, HidNpadButton_A}, {HidNpadButton_B, HidNpadButton_B}, {HidNpadButton_X, HidNpadButton_X}, {HidNpadButton_Y, HidNpadButton_Y},
                                    {HidNpadButton_ZR | HidNpadButton_RightSL, HidNpadButton_L}, {HidNpadButton_R | HidNpadButton_RightSR, HidNpadButton_R},
                                    {HidNpadButton_Plus, HidNpadButton_Plus}, {HidNpadButton_StickR, HidNpadButton_Minus},
                                    {HidNpadButton_StickRLeft, HidNpadButton_StickLLeft}, {HidNpadButton_StickRUp, HidNpadButton_StickLUp},
                                    {HidNpadButton_StickRRight, HidNpadButton_StickLRight}, {HidNpadButton_StickRDown, HidNpadButton_StickLDown}};
    u64 out = 0;
    for (const Is &i : upright ? (left ? k_left_up : k_right_up) : (left ? k_left : k_right))
        if (b & i.from) out |= i.to;
    return out;
}
struct Controllers {
    PadState p[5];  // players 1 to 4, and the console's own
    bool upright = false;  // how a single Joy-Con is held (Controls)
    void open() {
        for (int i = 0; i < 4; i++) padInitializeWithMask(&p[i], BITL(HidNpadIdType_No1 + i));
        padInitializeWithMask(&p[4], BITL(HidNpadIdType_Handheld));
    }
    void update(bool single_upright) {
        upright = single_upright;
        for (PadState &x : p) padUpdate(&x);
    }
    // (only one alone is turned: two together, a Pro Controller and the ones on the console are as they are)
    u64 of(const PadState &x) const {
        const u64 b = padGetButtons(&x);
        const u32 style = padGetStyleSet(&x), one = style & (HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight);
        const bool both = style & (HidNpadStyleTag_NpadFullKey | HidNpadStyleTag_NpadHandheld | HidNpadStyleTag_NpadJoyDual);
        return one && !both ? single(b, one == HidNpadStyleTag_NpadJoyLeft, upright) : b;
    }
    // player k of n at this console
    u64 buttons(int k, int n) const {
        if (n == 1) {  // (whichever)
            u64 b = 0;
            for (const PadState &x : p) b |= of(x);
            return b;
        }
        int others = 0;
        for (int i = 0; i < 4; i++) others += padIsConnected(&p[i]);
        const bool own = padIsConnected(&p[4]) && others < n;  // (the console's own is the first player's, if it is needed)
        if (own) return k ? of(p[k - 1]) : of(p[4]);
        return of(p[k]) | (k ? 0 : of(p[4]));
    }
};
void ask_controllers(int n, bool upright) {
    HidLaControllerSupportArg a;
    hidLaCreateControllerSupportArg(&a);
    a.hdr.player_count_min = 1, a.hdr.player_count_max = (s8)n;
    a.hdr.enable_take_over_connection = 1, a.hdr.enable_left_justify = 1, a.hdr.enable_permit_joy_dual = 1, a.hdr.enable_single_mode = n == 1;
    hidSetNpadJoyHoldType(upright ? HidNpadJoyHoldType_Vertical : HidNpadJoyHoldType_Horizontal);  // (how that screen shows a single one)
    const Result rc = hidLaShowControllerSupport(nullptr, &a);
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Vertical);
    if (R_FAILED(rc)) log("[pads] the console's controllers screen: %x\n", rc);
}

// ---------------------------------------------------------------- one game
constexpr int k_views[aspect::k_gb][4] = {{0, 0, 0, 0}, {284, 160, 256, 144}, {320, 180, 320, 180}, {384, 216, 384, 216}, {480, 270, 480, 270}, {640, 360, 640, 360}, {}, {}};

struct Playing {
    Options &o;
    Game m;
    Session link{m, [](u32 crc, u32 size, const std::string &path, double most) { return cartridge_find(k_base, crc, size, path, most); }, player_name()};
    Controllers pads;
    Keys keys[4];
    Tilt tilt;
    bool gone = false, keep_fast = false;  // gone: the GPU stopped
    s16 pcm[8192];
    std::string told;                      // a line at the bottom for a few seconds
    double told_at = 0, told_for = 3;
    bool over_on = false;
    u32 fps = 0;
    double ms = 0;
    gbxread::Readings now;                // the clocks and loads shown
    picture::Picture frame_px;            // the picture around the game, and where the game goes in it
    gbxdk::Around around;

    explicit Playing(Options &opts) : o(opts) {}
    int local_play() const { return m.local_play >= 0 ? m.local_play : o.cable; }  // 0 off, 1 local wireless, 2 the local network (nothing chosen: the first ones' "Connect by itself")
    int way() const { return local_play() == 2 ? Net::NETWORK : Net::WIRELESS; }  // to the others
    static constexpr double k_link_told = 6;  // seconds: what the link says, above all by which way it goes

    // + and - held together for six seconds close the game, as over a 3DS's or a DS's: what is left once it is told, 0 before, less than 0 at the end
    double combo_at = 0;
    int combo_left(bool both) {
        if (!both) return combo_at = 0, 0;
        if (!(combo_at > 0)) combo_at = seconds();
        const double t = seconds() - combo_at;
        return t >= 6 ? -1 : t >= 1.5 ? (int)(6 - t) + 1 : 0;
    }
    static std::string closing_in(int left) { return "Closing the game in " + std::to_string(left) + " s (keep holding + and -)"; }
    void tell(const std::string &t, double how_long = 3) {
        told = t, told_at = seconds(), told_for = how_long;
        if (!t.empty()) log("[told] %s\n", t.c_str());
        overlay();
    }
    // the frames a second and what is told, over the game
    void overlay() {
        memset(over, 0, 1280 * 720 * 4), over_version++, over_on = false;
        ui::Canvas c{over, 1280};
        const u32 bg = (ui::S_BG & 0xffffff) | 0xc8000000u;
        if (o.fps && fps) {  // (as over a DS game, and what the machine takes of each picture's 16.7)
            char t[64];
            snprintf(t, sizeof t, "%u FPS  %.1f ms", fps, ms);
            c.rect(8, 8, ui::text_w(t) + 16, 24, 0xa0000000u), over_on = true;
            c.text(16, 12, t, fps >= 58 ? 0xff60ff60u : fps >= 45 ? 0xff60ffffu : 0xff6060ffu);
        }
        for (int i = 0, y = o.fps && fps ? 34 : 8; i < 3 && o.stats && fps; i++) {  // (as over a 3DS game)
            static const char *const k_name[3] = {"CPU", "GPU", "RAM"};
            char t[40], load[8] = "";
            if (now.load[i] >= 0) snprintf(load, sizeof load, " %3d%%", now.load[i]);
            if (now.mhz[i]) snprintf(t, sizeof t, "%s %4u MHz%s", k_name[i], now.mhz[i], load);
            else if (*load) snprintf(t, sizeof t, "%s%s", k_name[i], load);
            else continue;
            c.rect(8, y, ui::text_w(t) + 16, 22, 0x90000000u), over_on = true;
            c.text(16, y + 3, t, now.load[i] >= 90 ? 0xff60ffffu : 0xffffffffu), y += 22;
        }
        if (!told.empty()) {
            const std::string t = ui::cut(told, 76);
            const int w = ui::text_w(t);
            c.rect((1280 - w) / 2 - 16, 668, w + 32, 32, bg), c.text((1280 - w) / 2, 676, t.c_str(), ui::S_TEXT), over_on = true;
        }
    }
    const u32 *picture(Machine &x) const { return x.wide ? x.wide->picture() : x.a ? gba_picture(*x.a) : gb_picture(*x.b); }
    bool present(bool with_menu) {
        static const float before[3] = {0, 0.3f, 0.5f}, grid[3] = {0, 0.2f, 0.4f};
        gbxdk::Look k;
        k.shape = o.aspect == aspect::GB_STRETCHED ? 16.0f / 9 : o.aspect == aspect::GB_TELEVISION ? 4.0f / 3 : 0;
        k.size = o.size, k.layout = o.layout, k.filter = o.filter_at, k.before = before[o.before], k.grid = grid[o.grid], k.around = around;
        gbxdk::Pane p[4];
        const int n = link.seats();
        if (n > 1 && k.around.holes >= n)  // (a hole for each player: in the order one reads, not by size)
            std::sort(k.around.hole, k.around.hole + n, [](const gbxdk::Box &a, const gbxdk::Box &b) { return abs(a.y - b.y) > std::min(a.h, b.h) / 2 ? a.y < b.y : a.x < b.x; });
        for (int i = 0; i < n; i++) {
            Machine &x = link.seat(i);
            p[i] = {picture(x), x.wide ? x.wide->w : m.w, x.wide ? x.wide->h : m.h};
        }
        if (!gbxdk::frame(k, p, n, with_menu || over_on ? over : nullptr, over_version)) gone = true;
        return !gone;
    }
    // the options, on all the machines here
    void apply() {
        m.colours(o.colours, o.shades);
        for (int i = 0; i < link.seats(); i++) {
            Machine &x = link.seat(i);
            if (i && x.a) memcpy(x.a->colours, m.a->colours, sizeof m.a->colours), x.a->plain = m.a->plain;
            if (i && x.b) memcpy(x.b->colours, m.b->colours, sizeof m.b->colours), memcpy(x.b->shades, m.b->shades, sizeof m.b->shades);
            x.widen(k_views[o.aspect][m.advance ? 0 : 2], k_views[o.aspect][m.advance ? 1 : 3]);
        }
        cable_threads(link.linked() && !code_alone() ? 3 : 1, [](int i) { svcSetThreadCoreMask(CUR_THREAD_HANDLE, i, BIT(i)); });
    }
    bool use_filter() {  // compiled, if it has to be
        if (gbxdk::filter_waits(o.filter_at)) message("One moment", "The filter is being compiled.", false);
        return gbxdk::filter_ready(o.filter_at);
    }
    void next_filter(int step) { o.filter_at = filters::next(o.filter_at, step), o.filter = filters::list()[(size_t)o.filter_at].file; }
    // the picture around the game that is chosen, read; one that can't be is said and left out
    std::string &picture_name() { return o.picture[m.advance]; }
    std::string use_picture() {
        if (frame_px.name == picture_name()) return "";
        around = {};
        frame_px = picture::load(picture_name(), m.dir);
        if (frame_px.px.empty()) return frame_px.name.empty() ? "" : "The picture " + frame_px.name + ": " + frame_px.why + ".";
        const std::vector<picture::Hole> h = picture::holes(frame_px);
        for (const picture::Hole &x : h)  // (what the game doesn't cover of one of a flat colour)
            for (int y = x.r.y; !x.clear && y < x.r.y + x.r.h; y++) std::fill_n(&frame_px.px[(size_t)y * gbxdk::k_w + x.r.x], x.r.w, 0xff000000u);
        around.px = frame_px.px.data(), around.version = frame_px.serial, around.front = !h.empty() && h[0].clear;
        const auto large = [&](size_t i) { return h[i].r.w * h[i].r.h * 3 >= h[0].r.w * h[0].r.h; };  // (beside the first: not a decoration's)
        for (size_t i = 0; i < h.size() && around.holes < gbxdk::k_panes && large(i); i++) around.hole[around.holes++] = {h[i].r.x, h[i].r.y, h[i].r.w, h[i].r.h};
        return "";
    }
    void next_picture(int step) {
        std::vector<std::string> all = picture::list(m.dir);
        all.insert(all.begin(), "");
        const auto it = std::find(all.begin(), all.end(), picture_name());
        const int n = (int)all.size(), at = it == all.end() ? 0 : (int)(it - all.begin());
        picture_name() = all[(size_t)((at + step + n) % n)];
    }

    bool may_load() const { return !link.linked(); }
    std::string save_state(int slot) {
        if (!may_load()) return "Not while linked: the others' games would be elsewhere.";
        char t[64];
        snprintf(t, sizeof t, "Saved in slot %d.", slot);
        return m.state_save(slot) ? t : "It couldn't be saved: is the card full?";
    }
    std::string load_state(int slot, bool *done = nullptr) {
        if (!may_load()) return "Not while linked: the others' games would be elsewhere.";
        char t[64];
        snprintf(t, sizeof t, slot == Game::k_undo ? "As it was before loading." : "Slot %d loaded.", slot);
        if (!m.state_there(slot)) return slot == Game::k_undo ? "Nothing to undo." : "That slot is empty.";
        if (!m.state_load(slot)) return "It is of another game or version.";
        if (m.wide) m.wide->forget();
        if (done) *done = true;
        return t;
    }

    // a frame while the menu is open: linked with others far away, the game goes on
    void behind() {
        link.poll();
        if (!link.remote() || !link.linked()) return;
        const u32 none[4] = {};
        int n = 0;
        if (link.step(none, pcm, 4096, &n, true)) gbxaudio::push(pcm, n);
    }

    enum Leave { STAY, TO_LIST };
    Leave menu();
    void open_menu(bool *close) {
        const Leave how = menu();
        gbxaudio::clear();
        if (how == TO_LIST) *close = true;
        else if (!use_filter()) tell("The filter couldn't be compiled: the reason is in log.txt.");
        else if (const std::string t = use_picture(); !t.empty()) tell(t);
        else overlay();
        apply();
        pads.update(o.single);
        for (int i = 0; i < 4; i++) keys[i].rest((u32)pads.buttons(i, link.seats()));
        save_options(o);
    }
    bool run(const std::string &rom);
};

// ---------------------------------------------------------------- the menu over the game (which waits meanwhile, unless it is linked with others far away)
// Laid out as the 3DS's and the DS's are (port/switch/frontend_switch.cpp, port/ds/switch/overlay.cpp): the same sections in the same order,
// and what more than one of them has, by the same name and with the same values.
const char *const k_size[] = {"Full height", "Whole multiples", "Whole multiples, cut", "Fill, edges cut", "2x", "3x", "4x"};
const char *const k_size_about[] = {"As large as fits, its shape kept.", "Pixel perfect: every pixel the same size, with a border.",
                                    "Pixel perfect and larger: the edges of the picture are left out.", "All of the screen, its shape kept: the edges are left out.",
                                    "Each pixel two of the screen's.", "Each pixel three of the screen's.", "Each pixel four of the screen's."};
const char *const k_grid[] = {"Off", "Light", "Strong"}, *const k_before[] = {"Off", "A little", "Half"}, *const k_colours[] = {"Plain", "Its own screen's"},
                  *const k_fast[] = {"2x", "3x", "4x", "All it can"}, *const k_layout[] = {"Automatic", "Side by side", "One above other"},
                  *const k_local[] = {"Off", "Local wireless (LDN)", "Local network"};

Playing::Leave Playing::menu() {
    enum { FPS, STATS, FAST, AGAIN, RESTORE, FILTER, GRID, COLOURS, SHADES, ASPECT, LAYOUT, SIZE, AROUND, SINGLE, KEYS_BACK, SLOT, SAVE, LOAD, UNDO, RESUME, LOCAL, HERE, PADS, MAKE, LOOK, LEAVE, EXACT, BEFORE,
           DO = 100 /* + an Action */, ROOM = 200 /* + its place */ };
    enum { S_GENERAL, S_GRAPHICS, S_SCREENS, S_CONTROLS, S_STATES, S_MULTIPLAYER, S_ADVANCED };
    ui::Screen s;
    const size_t cut = m.rom_path.find_last_of('/') + 1;
    s.title = m.rom_path.empty() ? "No cartridge" : ui::plain_name(m.rom_path.substr(cut, m.rom_path.rfind('.') - cut), 35);
    s.corner = (fps ? std::to_string(fps) + " FPS   " : "") + "Toronja Loader";
    s.sections = {"General", "Graphics", "Screens", "Controls", "Saved states", "Multiplayer", "Advanced options"};
    s.bg = (ui::S_BG & 0xffffff) | 0xf4000000u;  // (the game shows through, a little)
    const std::string whose = m.advance ? "The GBA's " : "The Game Boy's ";
    Touch touch;
    std::string said = link.said();
    bool draw = true, sure = false, looking = false;
    int again = -1, closing = 0;         // the option that asked for a second A; the seconds left to close the game
    Leave how = STAY;
    std::vector<int> row;                // which option each row is
    std::vector<Net::Room> rooms;
    double looked = 0, look_until = 0;
    int assign = -1;                     // the action whose buttons are being taken
    bool add_more = false, let_go = false, both_was = true;
    u32 taken = 0;
    u64 was = ~0ull;                     // (what is held on opening it is no press)
    double assign_from = 0;
    std::vector<u32> slot_px;
    int slot_seen = -1;
    float ms_seen = 0;
    double ms_at = seconds();
    for (bool on = true; on && appletMainLoop();) {
        behind();
        if (const std::string t = link.said(); !t.empty()) said = t, draw = true;
        if (seconds() - ms_at >= 1 || (ms_seen > 0 && !(gbxdk::measured() > 0))) {  // (what the filter takes; another one: not known yet)
            const float now_ms = std::round(gbxdk::measured() * 10) / 10;
            if (now_ms != ms_seen) ms_seen = now_ms, draw = true;
            ms_at = seconds();
        }
        const int n = (int)s.sections.size();
        row.clear(), s.rows.clear(), s.about.clear(), s.status = {};
        s.buttons = {"Back to the game", sure ? "A again: close" : "Close the game"};
        const bool pictures = s.section == S_GRAPHICS || s.section == S_SCREENS;
        s.help = !s.in_rows ? "A  OK      B  Back to the game" : pictures ? "Left/Right  Change      Hold Y  See it      B  Back"
                 : s.section == S_CONTROLS ? "A  Change      Y  One more      X  None      B  Back" : "Left/Right  Change      B  Back";
        auto add = [&](int which, const std::string &label, const std::string &value, bool dim = false) { row.push_back(which), s.rows.push_back({label, value, ui::S_VALUE, dim}); };
        const filters::Filter &filter = filters::list()[(size_t)o.filter_at];
        const bool plain = o.filter_at < filters::PLAIN;
        const bool linked = link.linked(), far = link.remote();
        if (s.section == S_GENERAL) {
            add(FPS, "Show FPS", o.fps ? "On" : "Off"), add(STATS, "Show clocks and load", o.stats ? "On" : "Off"), add(FAST, "Fast forward", k_fast[o.fast]);
            add(AGAIN, "Start the game again", again == AGAIN ? "press A again" : "press A", linked);
            add(RESTORE, "Restore default options", again == RESTORE ? "press A again" : "press A");
        } else if (s.section == S_GRAPHICS) {
            add(ASPECT, aspect::k_row, aspect::gb_name(o.aspect, m.advance));
            add(FILTER, "Picture filter", ui::plain_name(filter.name, 24)), add(GRID, "Lines between pixels", k_grid[o.grid], !plain);
            if (m.advance || m.color) add(COLOURS, "Colours", k_colours[o.colours]);
            else add(SHADES, "Colours", shade_names[o.shades]);
        } else if (s.section == S_SCREENS) {
            if (link.seats() == 2) add(LAYOUT, "Screen layout", k_layout[o.layout]);
            add(SIZE, "Screen size", k_size[o.size]), add(AROUND, "Picture around it", picture_name().empty() ? "None" : ui::plain_name(picture_name(), 26));
        } else if (s.section == S_CONTROLS) {
            auto button = [&](int i) {
                const std::vector<u32> &c = o.keys[(size_t)i];
                add(DO + i, (i < k_game_actions ? whose : "Combo: ") + action_names[i].label, i == assign ? "press it now..." : c.empty() ? "None: press A" : ui::cut(combos_text(c, false), 22));
            };
            add(SINGLE, "A single Joy-Con is held", o.single ? "Upright" : "Sideways");
            for (int i = DO_MENU + 1; i < k_actions; i++) button(i);
            button(DO_MENU);
            for (int i = 0; i < k_game_actions; i++) button(i);
            add(KEYS_BACK, "Every button back to its own", o.keys == combos_usual() ? "they are" : "press A");
        } else if (s.section == S_STATES) {
            unsigned used = 0;
            for (int i = 1; i <= 9; i++) used |= (unsigned)m.state_there(i) << i;
            row = {SLOT, SAVE, LOAD, UNDO, RESUME};
            s.rows = {{"Slot", "", ui::S_VALUE, false, used, o.slot}, {"Save here", "", ui::S_VALUE, linked}, {"Load it", "", ui::S_VALUE, linked || !(used >> o.slot & 1)},
                      {"Undo the last load", "", ui::S_VALUE, linked || !m.state_there(Game::k_undo)}, {"Go on where it was left", o.resume ? "On" : "Off"}};
            if (slot_seen != o.slot) slot_px = m.state_picture(o.slot), slot_seen = o.slot;
        } else if (s.section == S_MULTIPLAYER) {
            add(LOCAL, "Local play", k_local[local_play()], far);
            if (!far) add(HERE, "Players at this console", std::to_string(link.seats()));
            if (link.seats() > 1) add(PADS, "Their controllers", "press A");
            if (!far) {
                add(MAKE, "Make a room", "press A", !local_play()), add(LOOK, "Look for rooms", look_until > seconds() ? "Looking" : "press A", !local_play());
                if (look_until > seconds() && seconds() - looked > 0.5) {
                    rooms = link.rooms(), looked = seconds(), draw = true;
                    if (!rooms.empty()) look_until = std::max(look_until, seconds() + 20);
                }
                if (look_until <= seconds()) rooms.clear();
                for (size_t i = 0; i < rooms.size(); i++) {
                    const Net::Room &r = rooms[i];
                    const bool cube = r.kind == ROOM_GAMECUBE;
                    add(ROOM + (int)i, "Go to " + ui::plain_name(r.name, 14), cube ? "GameCube" : ui::plain_name(r.what, 14) + " " + std::to_string(r.players) + "/" + std::to_string(r.most));
                }
            } else {
                add(LEAVE, "Leave the room", "press A");
            }
            s.status = {link.about(), ui::S_VALUE};
        } else if (s.section == S_ADVANCED) {
            if (m.advance) add(EXACT, "Simulate a real GBA", m.exact ? "On" : "Off", linked);
            add(BEFORE, "Mix with the last one", k_before[o.before]);
        }
        s.item = std::clamp(s.item, 0, std::max(0, (int)s.rows.size() - 1));
        int here = s.in_rows && !row.empty() ? row[(size_t)s.item] : -1;
        // about the row; about the first, while the cursor is among the sections
        auto about = [&](const std::string &t) { s.about.push_back({t}); };
        switch (const int shown = row.empty() ? -1 : row[(size_t)(s.in_rows ? s.item : 0)]) {
        case FPS: about("The frame rate, in a corner while the game plays."); break;
        case STATS: about("The CPU's, the GPU's and the memory's clocks, and how busy each is, under the frame rate."); break;
        case RESTORE:
            about("Puts every option of these consoles' games back as it was at first, the buttons too, and the ones only this game has. Saves and saved states are not touched.");
            break;
        case FAST: about("How fast it goes. The buttons for it are under Controls: ZR while held and ZL on and off, if they weren't changed."); break;
        case AGAIN: about(linked ? "Not while linked." : "As if the console was turned off and on. What you haven't saved in the game is lost."); break;
        case FILTER: about(ui::plain_name(filters::about(o.filter_at), 240));
            if (o.filter_at > 0) {
                if (const std::string t = filters::warning(o.filter_at, filters::FOR_GB); !t.empty()) s.about.push_back({t, ui::S_TEXT});
                bool near_limit;
                if (const std::string t = filters::measured(0, ms_seen, near_limit); !t.empty()) s.about.push_back({t, near_limit ? ui::S_WARN : ui::S_TEXT});
            }
            break;
        case GRID: about(plain ? "A dark line around each of the game's pixels." : "Only with the filters None, Smooth and Whole pixels."); break;
        case COLOURS: about("As the game has them, or as its console's own screen showed them."); break;
        case SHADES: about("What the Game Boy's four greys are shown as."); break;
        case ASPECT: about(aspect::about_gb(o.aspect)); break;
        case LAYOUT: about("Where the two players' pictures go."); break;
        case SIZE: about(k_size_about[o.size]); break;
        case AROUND: about("Yours, from 3ds-nx/layouts/pictures: PNG, JPEG or BMP, 1280x720. The game goes in its largest hole: where it can be seen through, or a rectangle of one colour."); break;
        case SINGLE: about("Its buttons and its stick are turned to how it is held. Two together, or any other controller, are never turned."); break;
        case KEYS_BACK: about("The buttons and the combos of every game of these consoles, as they were at first."); break;
        case RESUME: about("The game is kept as it is on closing it, and goes on from there the next time."); break;
        case SLOT: case SAVE: case LOAD: case UNDO:
            if (linked) about("Not while linked: the others' games would be elsewhere.");
            break;
        case LOCAL:
            about("The link cable with other consoles, by itself when the game asks for it. They must have the same chosen here. Local wireless: from console to console, both with "
                  "this program opened over the same game. Local network: consoles on the same Wi-Fi or cable.");
            break;
        case HERE: about("The same game several times on this console, linked, each player with a controller and a save of their own."); break;
        case PADS: about("Which controller each player has."); break;
        case MAKE: case LOOK:
            about(!local_play() ? "Local play is off: choose in its row how the consoles meet."
                  : m.advance   ? "By hand, up to 4 players. Each console needs the file of every game in the room. A GameCube's game (Cachalote) is found here too."
                                : "By hand, 2 players. Each console needs the file of both games.");
            break;
        case LEAVE: about("Each one's game goes on alone."); break;
        case EXACT:
            about("This game only: the GBA's own timing, cycle by cycle, at its 59.73 pictures a second. For a game that says the emulator isn't supported; start it "
                  "again after. It asks more of the console, and fast forward is slower.");
            break;
        case BEFORE: about("For games that show something every other picture so that it looks see-through."); break;
        default:
            if (shown < DO || shown >= DO + k_actions) break;
            if (assign >= 0) {
                s.about.push_back({"Hold the button, or several together, and let them go.", ui::S_PICK});
                break;
            }
            if (const std::string t = combos_text(o.keys[(size_t)(shown - DO)], false); t.size() > 22) s.about.push_back({t, ui::S_TEXT});
            about(shown == DO + DO_MENU ? "+ and - together always open it too." : "A: press the new one, a button or several held together. Y: one more way, besides those it has. X: none.");
        }
        if (s.section == n) about("+ and - together, or B, do the same.");
        if (s.section == n + 1) about(o.resume ? "Closes the game. It goes on from here the next time." : "Closes the game. What you haven't saved in the game is lost.");
        if (!said.empty()) s.about.insert(s.about.begin(), ui::Line{said, ui::S_PICK});
        if (s.section == S_STATES) {  // (beside the slot's picture)
            std::vector<ui::Line> narrow;
            for (const ui::Line &l : s.about)
                for (const std::string &t : ui::wrap(l.text.c_str(), ui::k_pw - 60 - m.w)) narrow.push_back({t, l.colour});
            s.about = narrow;
        }
        if (draw) {
            draw = false;
            ui::Canvas c{over, 1280};
            ui::draw(c, s);
            if (s.section == S_STATES && !slot_px.empty() && here != RESUME) {  // the slot's picture, and when
                const int x0 = ui::k_px + ui::k_pw - 20 - m.w, y0 = 480;
                c.rect(x0 - 2, y0 - 2, m.w + 4, m.h + 4, ui::S_LINE);
                for (int y = 0; y < m.h; y++)
                    for (int x = 0; x < m.w; x++) over[(y0 + y) * 1280 + x0 + x] = slot_px[(size_t)(y * m.w + x)] | 0xff000000u;
                const time_t t = (time_t)m.state_time(o.slot);
                char when[32] = "";
                const struct tm *const l = t > 1000000000 ? localtime(&t) : nullptr;  // (a card that keeps no dates)
                if (l) strftime(when, sizeof when, "%Y-%m-%d %H:%M", l);
                c.text(ui::k_px + 20, 632, when, ui::S_DIM);
            }
            over_version++;
        }
        pads.update(o.single);  // (any of them; a single Joy-Con has the same buttons here as in the game)
        const u64 held = pads.buttons(0, 1);
        u64 down = held & ~was;
        was = held;
        if (const int left = combo_left(assign < 0 && (held & HidNpadButton_Plus) && (held & HidNpadButton_Minus)); left != closing) {
            if (left < 0) {
                how = TO_LIST;
                break;
            }
            said = left ? closing_in(left) : "", closing = left, draw = true;
        }
        // the picture without the menu, as it is now
        if (pictures && s.in_rows && (held & HidNpadButton_Y)) {
            if (!looking) {
                looking = true;
                if (!use_filter()) said = "It couldn't be compiled: the reason is in the game's log.txt.";
                if (const std::string t = use_picture(); !t.empty()) said = t;
                apply();
                memset(over, 0, 1280 * 720 * 4), over_version++;
            }
            if (!present(true)) return TO_LIST;
            continue;
        }
        if (looking) looking = false, draw = true;
        if (!present(true)) return TO_LIST;
        if (assign >= 0) {
            const u32 now = (u32)held & k_buttons;
            if (!let_go) let_go = !now, assign_from = seconds();
            else {
                taken |= now;
                const bool late = !taken && seconds() - assign_from > 6;
                if ((taken && !now) || late) {
                    std::vector<u32> &c = o.keys[(size_t)assign];
                    if (taken) {
                        if (!add_more) c.clear();
                        if (std::find(c.begin(), c.end(), taken) == c.end()) c.push_back(taken);
                        for (int i = 0; i < k_actions; i++)  // (two things can't be done by the same)
                            if (std::vector<u32> &d = o.keys[(size_t)i]; i != assign) d.erase(std::remove(d.begin(), d.end(), taken), d.end());
                    }
                    assign = -1, draw = true;
                }
            }
            both_was = true;
            continue;
        }
        const bool both = (held & HidNpadButton_Plus) && (held & HidNpadButton_Minus);
        if (both && !both_was) break;
        both_was = both;
        // a finger: a section or a row is chosen; a button, a row chosen already or its value also do what they are for
        if (touch.tapped()) {
            const ui::Hit h = ui::hit(s, touch.x, touch.y);
            const bool same = h.kind == ui::Hit::ROW && s.in_rows && s.item == h.index;
            if (h.kind == ui::Hit::NONE) continue;
            draw = true;
            if (h.kind == ui::Hit::BACK) down |= HidNpadButton_B;
            if (h.kind == ui::Hit::SECTION) s.section = h.index, s.in_rows = false, s.item = 0, sure = false, again = -1;
            if (h.kind == ui::Hit::BUTTON) sure &= s.section == n + h.index, s.section = n + h.index, s.in_rows = false, down |= HidNpadButton_A;
            if (h.kind == ui::Hit::ROW) {
                if (!same) again = -1;
                sure = false;
                s.in_rows = true, s.item = h.index;
                const int it = row[(size_t)s.item];
                const bool does = it == AGAIN || it == RESTORE || it == KEYS_BACK || it == SAVE || it == LOAD || it == UNDO || it == PADS || it == MAKE || it == LOOK || it == LEAVE || it >= ROOM;  // (not a choice)
                if (same || (it >= DO && it < DO + k_actions)) down |= h.step < 0 && !does && it < DO ? HidNpadButton_Left : HidNpadButton_A;
                else if (h.step && !does) down |= h.step < 0 ? HidNpadButton_Left : HidNpadButton_Right;
            }
            here = s.in_rows ? row[(size_t)s.item] : -1;
        }
        if (!down) continue;
        draw = true, said.clear();
        const int places = n + (int)s.buttons.size();
        const bool up = down & (HidNpadButton_Up | HidNpadButton_StickLUp), dn = down & (HidNpadButton_Down | HidNpadButton_StickLDown);
        const bool lf = down & (HidNpadButton_Left | HidNpadButton_StickLLeft), rt = down & (HidNpadButton_Right | HidNpadButton_StickLRight), a = down & HidNpadButton_A;
        if (down & HidNpadButton_B) {
            if (!s.in_rows) break;
            s.in_rows = false, again = -1;
            continue;
        }
        if (!s.in_rows) {
            if (up || dn) s.section = (s.section + (dn ? 1 : places - 1)) % places, s.item = 0, sure = false;
            else if (s.section < n && (rt || a)) s.in_rows = true, s.item = 0;
            else if (s.section == n && a) on = false;
            else if (s.section == n + 1 && a) {
                if (sure) how = TO_LIST, on = false;
                sure = true;
            }
            continue;
        }
        const int rows = (int)s.rows.size();
        if (up || dn) {
            s.item = (s.item + (dn ? 1 : rows - 1)) % rows, again = -1;
            continue;
        }
        if (here >= DO && here < DO + k_actions) {
            if (a || (down & HidNpadButton_Y)) assign = here - DO, add_more = !a, let_go = false, taken = 0, assign_from = seconds();
            else if (down & HidNpadButton_X) o.keys[(size_t)(here - DO)].clear();
            continue;
        }
        const int step = lf ? -1 : rt || a ? 1 : 0;
        if (!step) continue;
        auto turn = [&](int &v, int count) { v = (v + step + count) % count; };
        switch (here) {
        case FPS: turn(o.fps, 2); break;
        case STATS: turn(o.stats, 2); break;
        case FAST: turn(o.fast, 4); break;
        case AGAIN:
            if (!a || linked) break;
            if (again == AGAIN) {
                m.reset(), on = false;
                if (m.wide) m.wide->forget();
            }
            again = again == AGAIN ? -1 : AGAIN;
            break;
        case RESTORE:
            if (!a) break;
            if (again == RESTORE) {
                const Options first;
                const Combos usual = combos_usual();
                o = first, o.keys = usual, o.filter_at = filters::named(o.filter);
                if (!linked) m.simulate(false);
                if (!far) m.play_by(-1), rooms.clear(), look_until = 0, link.leave();
                said = "Every option is as it was at first.";
            }
            again = again == RESTORE ? -1 : RESTORE;
            break;
        case FILTER: next_filter(step); break;
        case GRID: turn(o.grid, 3); break;
        case COLOURS: turn(o.colours, 2); break;
        case SHADES: turn(o.shades, k_shades); break;
        case ASPECT: turn(o.aspect, aspect::k_gb); break;
        case LAYOUT: turn(o.layout, gbxdk::k_layouts); break;
        case SIZE: turn(o.size, gbxdk::k_sizes); break;
        case AROUND: next_picture(step); break;
        case SINGLE: turn(o.single, 2); break;
        case KEYS_BACK:
            if (a) o.keys = combos_usual();
            break;
        case SLOT: o.slot = (o.slot - 1 + step + 9) % 9 + 1; break;
        case SAVE:
            if (a) said = save_state(o.slot), slot_seen = -1;
            break;
        case LOAD:
        case UNDO:
            if (a) {
                bool done = false;
                said = load_state(here == UNDO ? (int)Game::k_undo : o.slot, &done);
                if (done) on = false;
            }
            break;
        case RESUME: turn(o.resume, 2); break;
        case LOCAL: {
            if (far) break;
            int by = local_play();
            turn(by, 3), m.play_by(by), rooms.clear(), look_until = 0, link.leave();
            break;
        }
        case HERE: {
            const int want = std::clamp(link.seats() + step, 1, link.most());
            if (want == link.seats()) break;
            message("One moment", "The players' games are being made ready.", false);
            m.flush(true);
            if (!link.split(want)) said = link.said();
            apply(), rooms.clear(), look_until = 0;
            break;
        }
        case PADS:
            if (a) ask_controllers(link.seats(), o.single);
            break;
        case MAKE:
            if (!a || !local_play()) break;
            message("One moment", "The room is being made.", false);
            if (link.open(way()) && link.host()) on = false;
            said = link.said();
            rooms.clear(), look_until = 0, apply();
            break;
        case LOOK:
            if (!a || !local_play()) break;
            message("One moment", "Looking for rooms.", false);
            if (link.open(way())) look_until = seconds() + 20, looked = 0;
            said = link.said();
            break;
        case LEAVE:
            if (a) link.bar(), link.leave(), apply();
            break;
        case EXACT:
            if (!linked) m.simulate(!m.exact);
            break;
        case BEFORE: turn(o.before, 3); break;
        default:
            if (here >= ROOM && a && here - ROOM < (int)rooms.size()) {
                message("One moment", "Going to the room.", false);
                if (link.join(rooms[(size_t)(here - ROOM)])) on = false;
                said = link.said(), rooms.clear(), look_until = 0;
            }
            break;
        }
    }
    if (link.looking()) link.leave();
    m.flush(true);
    if (how == STAY && !said.empty()) told = said, told_at = seconds(), told_for = k_link_told;
    return how;
}

// ---------------------------------------------------------------- playing
bool Playing::run(const std::string &rom) {
    if (rom == k_no_cartridge) m.files_none(k_base);
    else m.files(rom, k_base);
    freopen((m.dir + "/log.txt").c_str(), "w", stderr);
    setvbuf(stderr, nullptr, _IOLBF, 0);
    message("One moment", "The game's code is being translated.", false);
    const double t0 = seconds();
    std::string err;
    if (!m.open(&err)) return log("[game] %s\n", err.c_str()), message("It can't be played", err, true), true;
    log("[game] ready in %.2f s; %s\n", seconds() - t0, m.exact ? "simulating the console" : m.translated() ? "translated" : "interpreted: no memory for code");
    memset(over, 0, 1280 * 720 * 4), over_version++;
    if (o.resume && m.state_there(Game::k_auto)) {
        struct stat st;
        const s64 saved = stat(m.save_path.c_str(), &st) == 0 ? (s64)st.st_mtime : 0;
        if (saved > m.state_time(Game::k_auto) + 4) tell("The game's save is newer than where it was left: from the start.");
        else if (m.state_load(Game::k_auto)) tell("Where it was left.");
    }
    apply();
    if (!use_filter()) tell("The filter couldn't be compiled: the reason is in log.txt.");
    if (const std::string t = use_picture(); !t.empty()) tell(t);
    if (rom == k_no_cartridge) tell(!local_play() ? "Waiting for a program: + and -, Multiplayer." : local_play() == 2 ? "Waiting for a program over the local network." : "Waiting for a program over local wireless (LDN).", k_link_told);
    gbxaudio::clear();
    if (m.b && m.b->mbc == MBC_7) tilt.open();
    pads.open(), pads.update(o.single);
    keys[0].rest((u32)pads.buttons(0, 1));

    bool running = true, close = false, was_linked = false, both_was = true;
    int closing = 0;  // (+ and - held: the seconds left)
    u64 frames = 0, shown = 0, log_frames = 0;
    double sec = seconds(), busy = 0, worst = 0, log_at = sec, log_busy = 0, due = 0, owed = 0, before = sec;
    while (!close && (running = appletMainLoop())) {
        padUpdate(&pad), pads.update(o.single);
        const int seats = link.seats();
        u32 k[4] = {};
        Keys::Out first;
        for (int i = 0; i < seats; i++) {
            const Keys::Out x = keys[i].step(o.keys, (u32)pads.buttons(i, seats));
            static const u32 to[k_game_actions] = {K_A, K_B, K_START, K_SELECT, K_L, K_R, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_A, K_B};
            const bool beat = shown / 3 & 1;
            for (int d = 0; d < k_game_actions; d++)
                if ((x.held >> d & 1) && (d < DO_TURBO_A || beat)) k[i] |= to[d];
            if (!i) first = x;
        }
        const u64 raw = padGetButtons(&pad);
        auto pressed = [&](int what) { return first.pressed >> what & 1; };
        const bool both = (raw & HidNpadButton_Plus) && (raw & HidNpadButton_Minus), newly = both && !both_was;
        both_was = both;
        if (const int left = combo_left(both); left < 0) break;
        else if (left != closing) closing = left, tell(left ? closing_in(left) : "");
        if (pressed(DO_MENU) || newly) {
            open_menu(&close), both_was = true;
            fps = 0, sec = before = seconds(), frames = shown = 0, busy = worst = 0;
            continue;
        }
        if (pressed(DO_FAST_ON)) keep_fast = !keep_fast;
        if (pressed(DO_SAVE)) tell(save_state(o.slot));
        if (pressed(DO_LOAD)) tell(load_state(o.slot));
        if (pressed(DO_UNDO)) tell(load_state(Game::k_undo));
        if (pressed(DO_SLOT_UP) || pressed(DO_SLOT_DOWN)) {
            o.slot = (o.slot - 1 + (pressed(DO_SLOT_UP) ? 1 : 8)) % 9 + 1;
            tell("Slot " + std::to_string(o.slot) + (m.state_there(o.slot) ? "" : " (empty)"));
        }
        if (pressed(DO_FILTER)) {
            next_filter(1);
            const bool ok = use_filter();
            tell(ui::plain_name(filters::list()[(size_t)o.filter_at].name, 40) + (ok ? "" : ": it couldn't be compiled"));
        }
        if (pressed(DO_SIZE)) o.size = (o.size + 1) % gbxdk::k_sizes, tell(k_size[o.size]);
        if (pressed(DO_ASPECT)) o.aspect = (o.aspect + 1) % aspect::k_gb, apply(), tell(std::string(aspect::k_row) + ": " + aspect::gb_name(o.aspect, m.advance));

        if (tilt.on) tilt.read(&m.b->tilt_x, &m.b->tilt_y);
        if (const std::string t = link.said(); !t.empty()) tell(t, k_link_told);
        if (!link.linked()) link.poll();
        link.tend(local_play() != 0, way());
        const bool linked = link.linked(), fast = (keep_fast || (first.held >> DO_FAST & 1)) && !link.remote();
        if (linked != was_linked) was_linked = linked, apply();
        int most = !fast ? 1 : o.fast == 3 ? 100 : o.fast + 2;
        const double a = seconds();
        // (simulating the console: its frames come at its own pace, so about every four seconds one stays for two of the display's)
        bool wait = false;
        owed = fast ? std::min(owed + a - before, 0.05) : 0, before = a;  // (fast: as much sound as time goes by, and no more)
        if (!m.exact || fast || linked) {
            due = 0;
        } else {
            if (a - due > 0.1) due = a;
            wait = due - a > 0.004;
            if (a - due > 1 / m.rate) most = 2;  // (late: a picture is left out, not the game's speed)
            if (!wait) due += most / m.rate;
        }
        for (int i = 0; i < most && !wait; i++) {
            const bool last = i + 1 == most || (fast && seconds() - a > 0.012);
            int n = 0, ran = 1;
            if (linked) ran = link.step(k, pcm, 4096, &n);
            else m.frame(k[0], !last), n = m.audio(pcm, 2048);
            if (n && (!fast || owed > 0)) gbxaudio::push(pcm, n), owed -= 1 / m.rate;
            frames += (u64)ran;
            if (last || !ran || !link.linked() != !linked) break;
        }
        const double took = seconds() - a;
        if (!wait) busy += took, worst = std::max(worst, took), shown++, log_frames++, log_busy += took;
        m.flush(false);
        if (seconds() - sec >= 1) {
            fps = (u32)(frames / (seconds() - sec) + 0.5), ms = shown ? busy * 1000 / shown : 0;
            if (o.stats) now = gbxread::read();
            if (o.fps || o.stats) overlay();
            sec = seconds(), frames = shown = 0, busy = 0;
        }
        if (!told.empty() && seconds() - told_at > told_for) told.clear(), overlay();
        if (seconds() - log_at >= 10) {
            const u32 ran = gbxaudio::take_underruns();
            log("[stats] %.1f pictures a second; the machine takes %.2f ms of each, %.2f at most; the sound ran out %u times%s%s\n", log_frames / (seconds() - log_at),
                log_frames ? log_busy * 1000 / log_frames : 0, worst * 1000, ran, linked ? "; " : "", linked ? (link.about() + link.pace()).c_str() : "");
            log_at = seconds(), log_frames = 0, log_busy = worst = 0;
        }
        if (!present(false)) break;
    }
    gbxaudio::clear();
    tilt.close();
    link.end();
    gbxread::end();
    if (o.resume) m.flush(true), m.state_save(Game::k_auto);
    cable_threads(1);
    m.close();
    log("[game] closed\n");
    return !gone && running;
}
}  // namespace

bool play(const std::string &rom, Options &o) {
    const auto p = std::make_unique<Playing>(o);
    return p->run(rom);
}
}  // namespace app
