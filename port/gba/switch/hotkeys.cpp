// What each button does (hotkeys.h)
#include "hotkeys.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <algorithm>

namespace gbx {

const ActionName action_names[k_actions] = {
    {"a", "A", "A"}, {"b", "B", "B"}, {"start", "Start", "Plus"}, {"select", "Select", "Minus"}, {"l", "L", "L"}, {"r", "R", "R"},
    {"up", "Up", "Up, LUp"}, {"down", "Down", "Down, LDown"}, {"left", "Left", "Left, LLeft"}, {"right", "Right", "Right, LRight"},
    {"turbo_a", "A, again and again", "X"}, {"turbo_b", "B, again and again", "Y"},
    {"menu", "this menu", "Plus+Minus"}, {"fast", "fast while held", "ZR"}, {"fast_on", "fast, on and off", "ZL"},
    {"save", "save a state", "StickL+ZR"}, {"load", "load the state", "StickL+ZL"}, {"undo", "undo the load", ""},
    {"slot_next", "next slot", ""}, {"slot_last", "slot before", ""}, {"filter", "next filter", ""}, {"size", "next size", ""}, {"view", "next aspect ratio", ""}};

static const char *const k_file[24] = {"A", "B", "X", "Y", "StickL", "StickR", "L", "R", "ZL", "ZR", "Plus", "Minus", "Left", "Up", "Right", "Down",
                                       "LLeft", "LUp", "LRight", "LDown", "RLeft", "RUp", "RRight", "RDown"};
static const char *const k_shown[24] = {"A", "B", "X", "Y", "L3", "R3", "L", "R", "ZL", "ZR", "+", "-", "Left", "Up", "Right", "Down",
                                        "L stick left", "L stick up", "L stick right", "L stick down", "R stick left", "R stick up", "R stick right", "R stick down"};

bool combos_read(const std::string &text, std::vector<u32> &out) {
    u32 mask = 0;
    std::string word;
    bool ok = true;
    out.clear();
    for (size_t i = 0; i <= text.size(); i++) {
        const char c = i < text.size() ? text[i] : ',';
        if (c != ',' && c != '+') {
            if (c != ' ' && c != '\t' && c != '\r') word += c;
            continue;
        }
        if (!word.empty()) {
            int b = 0;
            while (b < 24 && strcasecmp(word.c_str(), k_file[b])) b++;
            if (b < 24) mask |= 1u << b;
            else ok = false;
            word.clear();
        }
        if (c == ',') {
            if (mask && std::find(out.begin(), out.end(), mask) == out.end()) out.push_back(mask);
            mask = 0;
        }
    }
    return ok;
}
std::string combos_text(const std::vector<u32> &c, bool file) {
    std::string t;
    for (const u32 m : c) {
        if (!t.empty()) t += file ? ", " : " or ";
        bool first = true;
        for (int b = 0; b < 24; b++)
            if (m >> b & 1) t += (first ? "" : file ? "+" : m >> 10 & 1 ? " and " : " + ") + std::string(file ? k_file[b] : k_shown[b]), first = false;
    }
    return t;
}
Combos combos_usual() {
    Combos c;
    for (int i = 0; i < k_actions; i++) combos_read(action_names[i].usual, c[(size_t)i]);
    return c;
}
Combos combos_load(const std::string &path) {
    Combos c = combos_usual();
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return c;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#') continue;
        std::string key(line, (size_t)(eq - line)), value = eq + 1;
        key.erase(std::remove_if(key.begin(), key.end(), [](char x) { return x == ' ' || x == '\t'; }), key.end());
        value.erase(std::remove(value.begin(), value.end(), '\n'), value.end());
        for (int i = 0; i < k_actions; i++) {
            std::vector<u32> v;
            if (!strcasecmp(key.c_str(), action_names[i].key) && combos_read(value, v)) c[(size_t)i] = v;
        }
    }
    fclose(f);
    return c;
}
bool combos_save(const std::string &path, const Combos &c) {
    FILE *f = fopen(path.c_str(), "w");
    if (!f) return false;
    fprintf(f, "# What each button does (the game's menu, Controls). A name, then a button, or several held together with +;\n"
               "# a comma between other ways to do the same; nothing: none. The buttons:\n#");
    for (const char *k : k_file) fprintf(f, " %s", k);
    fprintf(f, "\n# (StickL, StickR: a stick pressed in; LUp, RUp...: a stick moved. Plus and Minus together always open the menu.)\n");
    for (int i = 0; i < k_actions; i++) fprintf(f, "%s = %s\n", action_names[i].key, combos_text(c[(size_t)i], true).c_str());
    return fclose(f) == 0;
}

Keys::Out Keys::step(const Combos &c, u32 now) {
    now &= k_buttons;
    eaten &= now;
    // the combinations made; a longer one hides those inside it
    u32 made[k_actions * 2], from[k_actions * 2], shared = 0;
    int n = 0;
    for (u32 i = 0; i < k_actions; i++)
        for (const u32 m : c[i]) {
            if (!(m & (m - 1))) continue;
            shared |= m;
            if ((now & m) == m && n < k_actions * 2) made[n] = m, from[n++] = i;
        }
    Out o;
    u32 used = 0;
    for (int i = 0; i < n; i++) {
        bool inside = false;
        for (int k = 0; k < n; k++) inside |= made[k] != made[i] && (made[k] & made[i]) == made[i];
        if (!inside) o.held |= 1u << from[i];
        used |= made[i];
    }
    eaten |= used;
    // what is left, each by itself
    u32 lone = 0;
    for (int b = 0; b < 24; b++) {
        const u32 bit = 1u << b;
        if ((now & bit) && !(eaten & bit)) {
            if (age[b] < 200) age[b]++;
            if (!(shared & bit) || age[b] > 3) lone |= bit;
        } else {
            if (!(now & bit) && (shared & bit) && age[b] && age[b] <= 3) tap[b] = 4;  // (let go before it had begun)
            age[b] = 0;
            if (now & bit) tap[b] = 0;
        }
        if (tap[b]) tap[b]--, lone |= bit;
    }
    for (u32 i = 0; i < k_actions; i++)
        for (const u32 m : c[i])
            if (!(m & (m - 1)) && (lone & m)) o.held |= 1u << i;
    o.pressed = o.held & ~was;
    was = o.held;
    return o;
}

}  // namespace gbx
