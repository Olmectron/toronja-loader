// platform.h on Windows, with nothing but the system's own libraries: the window and its messages on a thread of their own, OpenGL through
// WGL, sound through waveOut, controllers through XInput. The window has a child of its size for OpenGL while a surface is there: the
// program's own pictures (the lists, the menus before a game) are the parent's.
#ifdef _WIN32
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <mmsystem.h>
#include <process.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <xinput.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <switch.h>

#include <dirent.h>
#include <sys/statvfs.h>

#include "nx/EGL/egl.h"
#include "nx/EGL/eglext.h"
#include "nx/glad/glad.h"
#include "platform.h"
#include "rt.h"

namespace {

HWND window, pane;        // the program's, and OpenGL's inside it
HDC pane_dc;
HANDLE window_ready;
DWORD window_thread_id;
std::atomic<bool> closed{false}, in_game{false}, full{false};
std::atomic<int> inside_w{1280}, inside_h{720};
const std::string k_name = "Toronja Loader (experimental)";  // the window's: this program is newer than the consoles'
constexpr UINT WM_CALL = WM_APP + 1;  // a function to run on the window's thread

std::wstring wide(const std::string &s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
    return w;
}
std::string narrow(const wchar_t *w) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), (int)s.size(), nullptr, nullptr);
    s.pop_back();
    return s;
}

// ---- input
// The keyboard as a controller: keys.txt beside the program has it, "button = key" lines (the letters, digits and names below)
struct Bound { const char *name; u64 button; int stick; bool second = false; };  // stick: 1-4 the left one's up, down, left, right; 5-8 the right one's; 9 upright
const Bound k_bound[] = {{"a", HidNpadButton_A, 0}, {"b", HidNpadButton_B, 0}, {"x", HidNpadButton_X, 0}, {"y", HidNpadButton_Y, 0}, {"l", HidNpadButton_L, 0},
    {"r", HidNpadButton_R, 0}, {"zl", HidNpadButton_ZL, 0}, {"zr", HidNpadButton_ZR, 0}, {"start", HidNpadButton_Plus, 0}, {"select", HidNpadButton_Minus, 0},
    {"up", HidNpadButton_Up, 0}, {"down", HidNpadButton_Down, 0}, {"left", HidNpadButton_Left, 0}, {"right", HidNpadButton_Right, 0},
    {"l3", HidNpadButton_StickL, 0}, {"r3", HidNpadButton_StickR, 0}, {"stick_up", 0, 1}, {"stick_down", 0, 2}, {"stick_left", 0, 3}, {"stick_right", 0, 4},
    {"c_up", 0, 5}, {"c_down", 0, 6}, {"c_left", 0, 7}, {"c_right", 0, 8}, {"upright", 0, 9}};
const char k_keys[] = "# The keyboard as a controller: button = key. A letter, a digit, or one of: enter, space, tab, shift, ctrl, backspace, up, down, left,\n"
                      "# right, f1 to f10, num0 to num9. Escape is the menu while a game is on, F11 the whole\n"
                      "# screen. In the lists and the menus the keys are the ones they name: A or Enter, B or Escape, X, Y, + and -, and the arrows.\n"
                      "# upright: stands the console up, as a game that looks at how it is held may ask, and lays it down again.\n"
                      "# Two players at this PC in a DS game: the second has a controller, or keys here with p2_ before the button (p2_a = num5).\n"
                      "a = a\nb = s\nx = z\ny = x\nl = q\nr = w\nzl = 1\nzr = 2\nstart = enter\nselect = backspace\nup = t\ndown = g\nleft = f\nright = h\nl3 = 3\nr3 = tab\n"
                      "stick_up = up\nstick_down = down\nstick_left = left\nstick_right = right\nc_up = i\nc_down = k\nc_left = j\nc_right = l\nupright = u\n";
int key_of(std::string s) {
    static const std::map<std::string, int> names = {{"enter", VK_RETURN}, {"space", VK_SPACE}, {"tab", VK_TAB}, {"shift", VK_SHIFT}, {"ctrl", VK_CONTROL},
        {"backspace", VK_BACK}, {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT}};
    for (char &c : s) c = (char)tolower((u8)c);
    if (s.size() == 1 && isalnum((u8)s[0])) return toupper((u8)s[0]);
    if (const auto it = names.find(s); it != names.end()) return it->second;
    if (s.size() >= 2 && s[0] == 'f') return VK_F1 + std::clamp(atoi(&s[1]), 1, 10) - 1;
    if (s.size() == 4 && !s.compare(0, 3, "num")) return VK_NUMPAD0 + s[3] - '0';
    return 0;
}
struct Key { int key; Bound to; };
std::vector<Key> read_keys() {
    const char *const path = CARD "/keys.txt";
    std::string text = k_keys;
    if (FILE *f = fopen(path, "rb")) {
        char b[4096];
        text.assign(b, fread(b, 1, sizeof b, f));
        fclose(f);
    } else if ((f = fopen(path, "wb"))) fwrite(k_keys, 1, sizeof k_keys - 1, f), fclose(f);
    std::vector<Key> v;
    for (size_t at = 0; at < text.size();) {
        const size_t e = std::min(text.find('\n', at), text.size());
        char name[16], key[16];
        bool second = false;
        if (sscanf(text.substr(at, e - at).c_str(), " %15[a-z0-9_] = %15[a-zA-Z0-9]", name, key) == 2) {
            if (!strncmp(name, "p2_", 3)) second = true, memmove(name, name + 3, strlen(name + 3) + 1);
            for (Bound b : k_bound)
                if (!strcmp(b.name, name) && key_of(key)) b.second = second, v.push_back({key_of(key), b});
        }
        at = e + 1;
    }
    if (std::none_of(v.begin(), v.end(), [](const Key &k) { return k.to.stick == 9 || k.key == 'U'; })) v.push_back({'U', {"upright", 0, 9}});  // (a file older than it)
    return v;
}

std::mutex input_lock;
bool held[256], stale[256], mouse_held;  // (stale: held since before the game or its menu took the keys)
int mouse_x, mouse_y;
u64 mouse_until;  // a press this short is still held for a moment, for the game to see it

void place_of(int x, int y) {  // the window's pixel, in the 1280x720 picture
    RECT r;
    GetClientRect(window, &r);
    const int w = std::max<int>(inside_w, 1), h = std::max<int>(inside_h, 1);
    mouse_x = (x - (r.right - w) / 2) * 1280 / w, mouse_y = (y - (r.bottom - h) / 2) * 720 / h;
}

// ---- the window
std::mutex picture_lock;
std::vector<u32> picture;  // blue first, as Windows has them
int picture_w, picture_h;

void measure() {
    RECT r;
    GetClientRect(window, &r);
    if (!r.right || !r.bottom) return;  // (put away)
    inside_w = std::min<int>(r.right, r.bottom * 16 / 9), inside_h = std::min<int>(r.bottom, r.right * 9 / 16);
    if (pane) MoveWindow(pane, 0, 0, r.right, r.bottom, FALSE);
}
void whole_screen(bool on) {
    static WINDOWPLACEMENT before = {sizeof before, 0, 0, {}, {}, {}};
    if (full == on) return;
    full = on;
    if (on) {
        MONITORINFO m = {sizeof m, {}, {}, 0};
        GetWindowPlacement(window, &before);
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m);
        SetWindowLongPtrW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPos(window, HWND_TOP, m.rcMonitor.left, m.rcMonitor.top, m.rcMonitor.right - m.rcMonitor.left, m.rcMonitor.bottom - m.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongPtrW(window, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowPlacement(window, &before);
        SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
}
void paint(HDC dc) {
    RECT r;
    GetClientRect(window, &r);
    const int w = inside_w, h = inside_h, x = (r.right - w) / 2, y = (r.bottom - h) / 2;
    const HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
    const RECT around[] = {{0, 0, r.right, y}, {0, y + h, r.right, r.bottom}, {0, y, x, y + h}, {x + w, y, r.right, y + h}};
    for (const RECT &a : around)
        if (a.right > a.left && a.bottom > a.top) FillRect(dc, &a, black);
    std::lock_guard<std::mutex> lk(picture_lock);
    if (picture.empty()) {
        const RECT all = {x, y, x + w, y + h};
        FillRect(dc, &all, black);
        return;
    }
    BITMAPINFO b = {};
    b.bmiHeader = {sizeof b.bmiHeader, picture_w, -picture_h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    SetStretchBltMode(dc, w == picture_w ? COLORONCOLOR : HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, x, y, w, h, 0, 0, picture_w, picture_h, picture.data(), &b, DIB_RGB_COLORS, SRCCOPY);
}
LRESULT CALLBACK on_message(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case WM_CALL: ((void (*)(void *))a)((void *)b); return 0;
    case WM_CLOSE: closed = true; return 0;
    case WM_SIZE: window = w, measure(), InvalidateRect(w, nullptr, FALSE); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT p;
        const HDC dc = BeginPaint(w, &p);
        paint(dc);
        EndPaint(w, &p);
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (a == VK_F11 || (a == VK_RETURN && m == WM_SYSKEYDOWN)) {
            if (!(b >> 30 & 1)) whole_screen(!full);
            return 0;
        }
        if (a == VK_F4 && m == WM_SYSKEYDOWN) break;
        if (a < 256) {
            std::lock_guard<std::mutex> lk(input_lock);
            held[a] = true;
        }
        return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (a < 256) {
            std::lock_guard<std::mutex> lk(input_lock);
            held[a] = stale[a] = false;
        }
        return 0;
    case WM_SYSCHAR: return 0;  // (no beep for alt and a key)
    case WM_KILLFOCUS: {
        std::lock_guard<std::mutex> lk(input_lock);
        memset(held, 0, sizeof held), memset(stale, 0, sizeof stale), mouse_held = false;
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP: {
        std::lock_guard<std::mutex> lk(input_lock);
        if (m == WM_LBUTTONDOWN) mouse_held = true, mouse_until = armGetSystemTick() + 50000000, SetCapture(w);
        if (mouse_held) place_of(GET_X_LPARAM(b), GET_Y_LPARAM(b));
        if (m == WM_LBUTTONUP) mouse_held = false, ReleaseCapture();
        return 0;
    }
    case WM_LBUTTONDBLCLK: return 0;
    }
    return DefWindowProcW(w, m, a, b);
}

// The picture's own window: black until there is a picture, and never again (the system would put it over the game's at any moment)
std::atomic<bool> pictured{false};
LRESULT CALLBACK on_picture(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m != WM_ERASEBKGND) return DefWindowProcW(w, m, a, b);
    RECT r;
    if (!pictured && GetClientRect(w, &r)) FillRect((HDC)a, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    return 1;
}

void window_thread(void *) {
    const HINSTANCE self = GetModuleHandleW(nullptr);
    WNDCLASSEXW c = {};
    c.cbSize = sizeof c, c.lpfnWndProc = on_message, c.hInstance = self, c.lpszClassName = L"ToronjaLoader";
    c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW), c.hIcon = LoadIconW(self, MAKEINTRESOURCEW(1));
    RegisterClassExW(&c);
    WNDCLASSEXW p = {};
    p.cbSize = sizeof p, p.style = CS_OWNDC, p.lpfnWndProc = on_picture, p.hInstance = self, p.lpszClassName = L"ToronjaLoaderPicture";
    RegisterClassExW(&p);
    // three quarters of the screen, 16:9 inside
    RECT area = {0, 0, 1280, 720};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    const int h = std::min<int>((area.bottom - area.top) * 3 / 4, (area.right - area.left) * 3 / 4 * 9 / 16);
    RECT r = {0, 0, h * 16 / 9, h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    const int w = r.right - r.left, all = r.bottom - r.top;
    window = CreateWindowExW(getenv("TORONJA_HIDDEN") ? WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW : 0, c.lpszClassName, wide(k_name).c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, area.left + (area.right - area.left - w) / 2,
                             area.top + (area.bottom - area.top - all) / 2, w, all, nullptr, nullptr, self, nullptr);
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(window, 20, &dark, sizeof dark);  // (DWMWA_USE_IMMERSIVE_DARK_MODE)
    measure();
    if (const char *v = getenv("TORONJA_HIDDEN")) SetWindowPos(window, HWND_BOTTOM, -20000 - 10 * atoi(v), 0, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE), ShowWindow(window, SW_SHOWNOACTIVATE);  // (tools/pc/drive.py)
    else ShowWindow(window, SW_SHOW);
    if (const char *v = getenv("TORONJA_FULL_SCREEN"); v && *v == '1') whole_screen(true);
    window_thread_id = GetCurrentThreadId();
    SetEvent(window_ready);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) TranslateMessage(&m), DispatchMessageW(&m);
}

template <class F> void on_window(F f) {  // on the window's thread, and waits for it
    desktop::open_window();
    if (GetCurrentThreadId() == window_thread_id) return f();
    SendMessageW(window, WM_CALL, (WPARAM)(void (*)(void *))[](void *p) { (*(F *)p)(); }, (LPARAM)&f);
}

}  // namespace

namespace desktop {

void open_window() {
    static std::once_flag once;
    std::call_once(once, [] {
        window_ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        _beginthread(window_thread, 0, nullptr);
        WaitForSingleObject(window_ready, INFINITE);
    });
}
bool closing() { return closed; }
void title(const std::string &game) {
    open_window();
    SetWindowTextW(window, wide((game.empty() ? "" : game + " - ") + k_name).c_str());
}
void playing(bool on) {
    if (in_game == on) return;
    std::lock_guard<std::mutex> lk(input_lock);
    in_game = on;
    for (int k = 0; k < 256; k++) stale[k] |= held[k];  // (the key that opened the menu isn't pressed in it)
}
void stay_awake(bool on) {
    on_window([on] { SetThreadExecutionState(on ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED : ES_CONTINUOUS); });  // (it is a thread's)
}

void show(const uint32_t *pixels, int w, int h) {
    open_window();
    {
        std::lock_guard<std::mutex> lk(picture_lock);
        picture.resize((size_t)w * h), picture_w = w, picture_h = h;
        for (size_t i = 0; i < picture.size(); i++) picture[i] = (pixels[i] & 0xFF00) | (pixels[i] & 0xFF) << 16 | (pixels[i] >> 16 & 0xFF);
    }
    InvalidateRect(window, nullptr, FALSE);
}

void inside(int *w, int *h) { *w = inside_w, *h = inside_h; }

namespace {
const std::vector<Key> &keys() {
    static const std::vector<Key> k = read_keys();
    return k;
}
// The controllers there are, in order: looked for every two seconds (asking for one that isn't there is slow). mine: the state of one of them
int controllers(int mine = -1, XINPUT_STATE *s = nullptr) {
    static std::mutex lock;
    std::lock_guard<std::mutex> lk(lock);
    static bool there[4];
    static u64 look;
    XINPUT_STATE now;
    const bool all = armGetSystemTick() >= look;
    if (all) look = armGetSystemTick() + 2000000000;
    int n = 0;
    for (int i = 0; i < 4; i++) {
        if (there[i] || all) there[i] = XInputGetState(i, &now) == ERROR_SUCCESS;
        if (there[i] && n++ == mine && s) *s = now;
    }
    return n;
}
Input read_input(int player);  // (-1: everything together)
}  // namespace
Input input() { return read_input(-1); }
Input input_of(int player) { return read_input(player); }
bool has_input(int player) {
    if (!player || controllers()) return true;
    for (const Key &k : keys())
        if (k.to.second) return true;
    return false;
}
namespace {
Input read_input(int player) {
    Input in = {};
    int sticks[4] = {};
    {
        std::lock_guard<std::mutex> lk(input_lock);
        const auto down = [](int key) { return held[key] && !stale[key]; };
        if (!in_game && player < 1) {  // the lists and the menus: the buttons they name are the keys with that letter
            static const struct { int key; u64 button; } k_menu[] = {
                {'A', HidNpadButton_A}, {VK_RETURN, HidNpadButton_A}, {'B', HidNpadButton_B}, {VK_ESCAPE, HidNpadButton_B}, {VK_BACK, HidNpadButton_B}, {'X', HidNpadButton_X},
                {'Y', HidNpadButton_Y}, {VK_OEM_PLUS, HidNpadButton_Plus}, {VK_ADD, HidNpadButton_Plus}, {VK_OEM_MINUS, HidNpadButton_Minus}, {VK_SUBTRACT, HidNpadButton_Minus},
                {VK_UP, HidNpadButton_Up}, {VK_DOWN, HidNpadButton_Down}, {VK_LEFT, HidNpadButton_Left}, {VK_RIGHT, HidNpadButton_Right}, {VK_PRIOR, HidNpadButton_L},
                {VK_NEXT, HidNpadButton_R}, {'V', HidNpadButton_StickR}, {'S', HidNpadButton_StickL}, {'1', HidNpadButton_ZL}, {'2', HidNpadButton_ZR}};
            for (const auto &k : k_menu)
                if (down(k.key)) in.buttons |= k.button;
            sticks[3] = (int)down('I') - (int)down('K');  // (the size in the layouts' editor)
        } else if (player < 1 && down(VK_ESCAPE)) in.buttons |= HidNpadButton_Plus | HidNpadButton_Minus;
        static bool upright, was;
        bool pressed = false;
        for (const Key &k : keys())
            if (in_game && k.to.second == (player == 1) && down(k.key)) {
                in.buttons |= k.to.button;
                if (k.to.stick == 9) pressed = true;
                else if (k.to.stick) sticks[(k.to.stick - 1) / 4 * 2 + ((k.to.stick - 1) % 4 < 2)] += (k.to.stick - 1) % 4 == 0 || (k.to.stick - 1) % 4 == 3 ? 1 : -1;
            }
        if (player < 1 && pressed && !was) upright = !upright;
        if (player < 1) was = pressed;
        in.upright = upright;
        in.touch = player < 1 && (mouse_held || armGetSystemTick() < mouse_until) && mouse_x >= 0 && mouse_x < 1280 && mouse_y >= 0 && mouse_y < 720;
        in.x = mouse_x, in.y = mouse_y;
    }
    for (int i = 0; i < 4; i += 2) {  // (a corner is as far as a side)
        const int reach = sticks[i] && sticks[i + 1] ? 23170 : 32767;
        (i ? in.rx : in.lx) = std::clamp(sticks[i], -1, 1) * reach, (i ? in.ry : in.ly) = std::clamp(sticks[i + 1], -1, 1) * reach;
    }

    // the controller: the first there is; of two players, the second's is the last of two, or the only one
    const int n = controllers(), mine = player < 0 ? 0 : player ? std::min(n, 2) - 1 : n >= 2 ? 0 : -1;
    XINPUT_STATE s;
    if (mine < 0 || controllers(mine, &s) <= mine || GetForegroundWindow() != window) return in;
    // by its place, not its letter: a 3DS's A is on the right
    static const struct { WORD from; u64 to; } k_map[] = {{XINPUT_GAMEPAD_B, HidNpadButton_A}, {XINPUT_GAMEPAD_A, HidNpadButton_B}, {XINPUT_GAMEPAD_Y, HidNpadButton_X},
        {XINPUT_GAMEPAD_X, HidNpadButton_Y}, {XINPUT_GAMEPAD_LEFT_SHOULDER, HidNpadButton_L}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, HidNpadButton_R},
        {XINPUT_GAMEPAD_START, HidNpadButton_Plus}, {XINPUT_GAMEPAD_BACK, HidNpadButton_Minus}, {XINPUT_GAMEPAD_DPAD_UP, HidNpadButton_Up},
        {XINPUT_GAMEPAD_DPAD_DOWN, HidNpadButton_Down}, {XINPUT_GAMEPAD_DPAD_LEFT, HidNpadButton_Left}, {XINPUT_GAMEPAD_DPAD_RIGHT, HidNpadButton_Right},
        {XINPUT_GAMEPAD_LEFT_THUMB, HidNpadButton_StickL}, {XINPUT_GAMEPAD_RIGHT_THUMB, HidNpadButton_StickR}};
    for (const auto &m : k_map)
        if (s.Gamepad.wButtons & m.from) in.buttons |= m.to;
    if (s.Gamepad.bLeftTrigger > 60) in.buttons |= HidNpadButton_ZL;
    if (s.Gamepad.bRightTrigger > 60) in.buttons |= HidNpadButton_ZR;
    if (!in.lx && !in.ly) in.lx = s.Gamepad.sThumbLX, in.ly = s.Gamepad.sThumbLY;
    if (!in.rx && !in.ry) in.rx = s.Gamepad.sThumbRX, in.ry = s.Gamepad.sThumbRY;
    return in;
}
}  // namespace

// ---- sound
namespace {
HWAVEOUT out;
HANDLE played;
struct Piece { WAVEHDR head; void *of; };
std::deque<Piece *> queued;
std::mutex sound_lock;

// Windows can take for good to open its sound (a device that went away badly), and the game would stand still with it: another thread asks,
// and without an answer in two seconds the game goes on in silence. Should the answer come later, the next opening is a normal one
struct Opening {
    std::mutex lock;
    HWAVEOUT out = nullptr;
    bool answered = false, left = false;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Opening() { CloseHandle(done); }
};
std::atomic<bool> no_answer{false};
bool open_in_time(const WAVEFORMATEX &f) {
    if (no_answer) return false;
    const auto o = std::make_shared<Opening>();
    std::thread([o, f, played = played] {
        HWAVEOUT h = nullptr;
        if (waveOutOpen(&h, WAVE_MAPPER, &f, (DWORD_PTR)played, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) h = nullptr;
        std::lock_guard<std::mutex> lk(o->lock);
        if (o->left) {
            if (h) waveOutClose(h);
            no_answer = false;
            return;
        }
        o->out = h, o->answered = true;
        SetEvent(o->done);
    }).detach();
    WaitForSingleObject(o->done, 2000);
    std::lock_guard<std::mutex> lk(o->lock);
    if (o->answered) return (out = o->out) != nullptr;
    o->left = no_answer = true;
    LOG("[sound] Windows' sound output doesn't answer: the game goes on without sound\n");
    return false;
}
}  // namespace
bool sound_open() {
    std::lock_guard<std::mutex> lk(sound_lock);
    if (out) return true;
    WAVEFORMATEX f = {WAVE_FORMAT_PCM, 2, 48000, 48000 * 4, 4, 16, 0};
    if (!played) played = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return open_in_time(f);
}
void sound_close() {
    std::lock_guard<std::mutex> lk(sound_lock);
    if (!out) return;
    waveOutReset(out);
    for (Piece *p : queued) waveOutUnprepareHeader(out, &p->head, sizeof p->head), delete p;
    queued.clear();
    waveOutClose(out), out = nullptr;
    SetEvent(played);
}
bool sound_add(void *piece, const int16_t *samples, size_t bytes) {
    std::lock_guard<std::mutex> lk(sound_lock);
    if (!out) return false;
    Piece *p = new Piece{};
    p->head.lpData = (char *)samples, p->head.dwBufferLength = (DWORD)bytes, p->of = piece;
    waveOutPrepareHeader(out, &p->head, sizeof p->head);
    if (waveOutWrite(out, &p->head, sizeof p->head) != MMSYSERR_NOERROR) return waveOutUnprepareHeader(out, &p->head, sizeof p->head), delete p, false;
    queued.push_back(p);
    return true;
}
void *sound_finished() {
    for (;;) {
        {
            std::lock_guard<std::mutex> lk(sound_lock);
            if (!out || queued.empty()) return nullptr;
            if (Piece *p = queued.front(); p->head.dwFlags & WHDR_DONE) {
                void *of = p->of;
                waveOutUnprepareHeader(out, &p->head, sizeof p->head);
                queued.pop_front();
                return delete p, of;
            }
        }
        WaitForSingleObject(played, 100);
    }
}

// ---- what is asked of the player with a window of its own
namespace {
struct Asked { std::wstring text; bool ok; size_t most; bool numbers, password; std::wstring what, button; };
INT_PTR CALLBACK on_dialog(HWND d, UINT m, WPARAM a, LPARAM b) {
    Asked *q = (Asked *)GetWindowLongPtrW(d, GWLP_USERDATA);
    switch (m) {
    case WM_INITDIALOG: {
        SetWindowLongPtrW(d, GWLP_USERDATA, b);
        q = (Asked *)b;
        const int k = GetDpiForWindow(d);
        const auto px = [k](int v) { return MulDiv(v, k, 96); };
        const HFONT font = CreateFontW(-px(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
        const auto add = [&](const wchar_t *kind, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) {
            const HWND c = CreateWindowExW(!wcscmp(kind, L"EDIT") ? WS_EX_CLIENTEDGE : 0, kind, text, WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), d, (HMENU)(INT_PTR)id, nullptr, nullptr);
            SendMessageW(c, WM_SETFONT, (WPARAM)font, 0);
            return c;
        };
        add(L"STATIC", q->what.c_str(), 0, 16, 14, 448, 44, 10);
        const HWND e = add(L"EDIT", q->text.c_str(), WS_TABSTOP | ES_AUTOHSCROLL | (q->password ? ES_PASSWORD : 0), 16, 62, 448, 30, 11);
        if (q->most) SendMessageW(e, EM_LIMITTEXT, q->most, 0);
        SendMessageW(e, EM_SETSEL, 0, -1);
        add(L"BUTTON", q->button.empty() ? L"OK" : q->button.c_str(), WS_TABSTOP | BS_DEFPUSHBUTTON, 248, 108, 104, 32, IDOK);
        add(L"BUTTON", L"Cancel", WS_TABSTOP, 360, 108, 104, 32, IDCANCEL);
        RECT r = {0, 0, px(480), px(156)}, o;
        AdjustWindowRect(&r, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE);
        GetWindowRect(window, &o);
        const int w = r.right - r.left, h = r.bottom - r.top;
        SetWindowPos(d, HWND_TOP, (o.left + o.right - w) / 2, (o.top + o.bottom - h) / 2, w, h, 0);
        SetFocus(e);
        return FALSE;
    }
    case WM_COMMAND:
        if (LOWORD(a) != IDOK && LOWORD(a) != IDCANCEL) return FALSE;
        if ((q->ok = LOWORD(a) == IDOK)) {
            wchar_t t[1024] = {};
            GetDlgItemTextW(d, 11, t, 1024);
            q->text = t;
        }
        EndDialog(d, 0);
        return TRUE;
    }
    return FALSE;
}
}  // namespace
bool ask_text(const std::string &what, const std::string &ok, size_t most, bool numbers, bool password, std::string &text) {
    Asked q{wide(text), false, most, numbers, password, wide(what), wide(ok)};
    alignas(8) struct { DLGTEMPLATE t; WORD menu, kind, title[16]; } box = {{WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, 0, 0, 0, 0, 200, 80}, 0, 0, {}};
    on_window([&] { DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &box.t, window, on_dialog, (LPARAM)&q); });
    if (q.ok) text = narrow(q.text.c_str());
    return q.ok;
}
bool ask_folder(std::string &path) {
    bool ok = false;
    on_window([&] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        IFileOpenDialog *d = nullptr;
        IShellItem *i = nullptr;
        PWSTR p = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)))) {
            d->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            d->SetTitle(L"The folder with your games");
            if (SUCCEEDED(d->Show(window)) && SUCCEEDED(d->GetResult(&i)) && SUCCEEDED(i->GetDisplayName(SIGDN_FILESYSPATH, &p))) path = narrow(p), ok = true;
        }
        if (p) CoTaskMemFree(p);
        if (i) i->Release();
        if (d) d->Release();
    });
    std::replace(path.begin(), path.end(), '\\', '/');
    return ok;
}
std::string bad_place() {
    if (FILE *f = fopen(CARD "/3ds-nx/write.tmp", "wb")) fclose(f), remove(CARD "/3ds-nx/write.tmp");
    else return "Saves and settings are kept beside this program, and nothing can be written in its folder.\n\nMove it to a folder of yours, and open it again.";
    if (getenv("TORONJA_DATA")) return "";
    wchar_t p[MAX_PATH], t[MAX_PATH], full[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, p), GetTempPathW(MAX_PATH, t);
    if (!GetLongPathNameW(t, full, MAX_PATH)) return "";
    const size_t n = wcslen(full);
    return n > 3 && !_wcsnicmp(p, full, n) ? "This program is in Windows' temporary folder, as when it is opened without taking it out of its .zip: Windows empties it, and your saves would go with it."
                                             "\n\nTake everything out of the .zip to a folder of its own, and open it there." : "";
}
void message(const std::string &text) {
    if (getenv("TORONJA_HIDDEN")) return (void)fprintf(stderr, "%s\n", text.c_str());
    on_window([&] { MessageBoxW(window, wide(text).c_str(), L"Toronja Loader", MB_OK | MB_ICONWARNING); });
}

// ---- the system
int language() {
    const LANGID l = GetUserDefaultUILanguage();
    const int sub = SUBLANGID(l);
    switch (PRIMARYLANGID(l)) {
    case LANG_JAPANESE: return SetLanguage_JA;
    case LANG_ENGLISH: return sub == SUBLANG_ENGLISH_US ? SetLanguage_ENUS : SetLanguage_ENGB;
    case LANG_FRENCH: return sub == SUBLANG_FRENCH_CANADIAN ? SetLanguage_FRCA : SetLanguage_FR;
    case LANG_GERMAN: return SetLanguage_DE;
    case LANG_ITALIAN: return SetLanguage_IT;
    case LANG_SPANISH: return sub == SUBLANG_SPANISH || sub == SUBLANG_SPANISH_MODERN ? SetLanguage_ES : SetLanguage_ES419;
    case LANG_CHINESE: return sub == SUBLANG_CHINESE_SIMPLIFIED ? SetLanguage_ZHHANS : SetLanguage_ZHHANT;
    case LANG_KOREAN: return SetLanguage_KO;
    case LANG_DUTCH: return SetLanguage_NL;
    case LANG_PORTUGUESE: return sub == SUBLANG_PORTUGUESE_BRAZILIAN ? SetLanguage_PTBR : SetLanguage_PT;
    case LANG_RUSSIAN: return SetLanguage_RU;
    }
    return -1;
}
int battery() {
    SYSTEM_POWER_STATUS s;
    return GetSystemPowerStatus(&s) && s.BatteryLifePercent <= 100 ? s.BatteryLifePercent : 100;
}
long long utc_offset() {
    TIME_ZONE_INFORMATION z;
    const DWORD k = GetTimeZoneInformation(&z);
    return -60ll * (z.Bias + (k == TIME_ZONE_ID_DAYLIGHT ? z.DaylightBias : z.StandardBias));
}
int processors() {
    SYSTEM_INFO i;
    GetSystemInfo(&i);
    return (int)i.dwNumberOfProcessors;
}
void memory(uint64_t *used, uint64_t *total) {
    MEMORYSTATUSEX m = {};
    m.dwLength = sizeof m;
    GlobalMemoryStatusEx(&m);
    *total = m.ullTotalPhys, *used = m.ullTotalPhys - m.ullAvailPhys;
}
void sooner(bool on) { SetThreadPriority(GetCurrentThread(), on ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_NORMAL); }
void nap(long long ns) {
    static thread_local const struct Timer {
        HANDLE h = CreateWaitableTimerExW(nullptr, nullptr, 2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
        ~Timer() { if (h) CloseHandle(h); }
    } timer;
    LARGE_INTEGER due;
    due.QuadPart = -std::max(ns / 100, 1ll);
    if (timer.h && SetWaitableTimer(timer.h, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer.h, INFINITE);
    else Sleep(1);
}
void again(bool restart) {
    fflush(nullptr);
    if (restart) {
        wchar_t self[MAX_PATH];
        GetModuleFileNameW(nullptr, self, MAX_PATH);
        std::wstring line = L"\"" + std::wstring(self) + L"\"";
        SetEnvironmentVariableW(L"TORONJA_FULL_SCREEN", full ? L"1" : nullptr);
        STARTUPINFOW s = {};
        s.cb = sizeof s;
        PROCESS_INFORMATION p;
        CreateProcessW(self, line.data(), nullptr, nullptr, getenv("TORONJA_HIDDEN") != nullptr /* (a test's output) */, 0, nullptr, nullptr, &s, &p);
    }
    TerminateProcess(GetCurrentProcess(), 0);  // (the game's threads are where they are: nothing is taken apart around them)
    for (;;) {}
}

// ---- the picture OpenGL draws
namespace {
std::atomic<int> want_w{1280}, want_h{720};
}
void surface_size(int w, int h) { want_w = w, want_h = h; }

}  // namespace desktop

#define X(name, type) type desktop_##name;
TORONJA_GL(X)
#undef X

namespace {
HMODULE opengl;
HWND aside;  // a window never shown: contexts that draw nothing to one are current on it
int pixel_format;
thread_local EGLint egl_error = 0x3000;
typedef HGLRC(WINAPI *CreateAttribs)(HDC, HGLRC, const int *);
typedef BOOL(WINAPI *ChooseFormat)(HDC, const int *, const FLOAT *, UINT, int *, UINT *);
CreateAttribs create_attribs;
ChooseFormat choose_format;
BOOL(WINAPI *swap_interval)(int);

template <class F> F gl_function(const char *name) {
    if (!opengl) opengl = LoadLibraryW(L"opengl32.dll");
    PROC p = wglGetProcAddress(name);
    if (!p || (INT_PTR)p == 1 || (INT_PTR)p == 2 || (INT_PTR)p == 3 || (INT_PTR)p == -1) p = GetProcAddress(opengl, name);
    return (F)(void *)p;
}
bool start_gl() {  // (TORONJA_NO_GL: for tests, a PC without it.) WGL's own newer functions are only to be had with a context of the old kind current
    static const bool ok = [] {
        bool ok = false;
        if (getenv("TORONJA_NO_GL")) return ok;
        on_window([&] {
            const HINSTANCE self = GetModuleHandleW(nullptr);
            const HWND first = CreateWindowExW(0, L"ToronjaLoaderPicture", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, self, nullptr);
            aside = CreateWindowExW(0, L"ToronjaLoaderPicture", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, self, nullptr);
            PIXELFORMATDESCRIPTOR d = {};
            d.nSize = sizeof d, d.nVersion = 1, d.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, d.cColorBits = 32;
            const HDC dc = GetDC(first);
            if (!SetPixelFormat(dc, ChoosePixelFormat(dc, &d), &d)) return;
            const HGLRC old = wglCreateContext(dc);
            if (!old || !wglMakeCurrent(dc, old)) return;
            create_attribs = gl_function<CreateAttribs>("wglCreateContextAttribsARB");
            choose_format = gl_function<ChooseFormat>("wglChoosePixelFormatARB");
            swap_interval = gl_function<BOOL(WINAPI *)(int)>("wglSwapIntervalEXT");
            // draw to a window, OpenGL, two buffers, 8 bits a colour, no depth
            const int want[] = {0x2001, 1, 0x2010, 1, 0x2011, 1, 0x2003, 0x2027, 0x2015, 8, 0x2017, 8, 0x2019, 8, 0x2022, 0, 0};
            UINT n = 0;
            const HDC to = GetDC(aside);
            if (create_attribs && choose_format && choose_format(to, want, nullptr, 1, &pixel_format, &n) && n) {
                DescribePixelFormat(to, pixel_format, sizeof d, &d);
                ok = SetPixelFormat(to, pixel_format, &d);
            }
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(old);
            DestroyWindow(first);
        });
        return ok;
    }();
    return ok;
}

// the picture that stands for the window's framebuffer, of the context that has the surface
GLuint surface_fbo, surface_tex, bound_draw, bound_read;
int surface_w, surface_h;
void surface_ready() {
    const int w = desktop::want_w, h = desktop::want_h;
    if (surface_fbo && w == surface_w && h == surface_h) return;
    GLint was = 0, texture = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &texture);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &was);
    if (!surface_fbo) glGenFramebuffers(1, &surface_fbo);
    if (surface_tex) glDeleteTextures(1, &surface_tex);
    glGenTextures(1, &surface_tex);
    glBindTexture(GL_TEXTURE_2D, surface_tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, w, h);
    desktop_glBindFramebuffer(GL_READ_FRAMEBUFFER, surface_fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, surface_tex, 0);
    desktop_glBindFramebuffer(GL_READ_FRAMEBUFFER, was);
    glBindTexture(GL_TEXTURE_2D, texture == (GLint)surface_tex ? 0 : texture);
    surface_w = w, surface_h = h;
}
PFNGLBINDFRAMEBUFFERPROC bind_framebuffer;
PFNGLDRAWBUFFERPROC draw_buffer;
PFNGLREADBUFFERPROC read_buffer;
}  // namespace

void desktop_glBindFramebuffer(GLenum target, GLuint fb) {
    if (!fb) surface_ready(), fb = surface_fbo;
    if (target != GL_READ_FRAMEBUFFER) bound_draw = fb;
    if (target != GL_DRAW_FRAMEBUFFER) bound_read = fb;
    bind_framebuffer(target, fb);
}
void desktop_glDrawBuffer(GLenum b) { draw_buffer(b == GL_BACK && bound_draw ? GL_COLOR_ATTACHMENT0 : b); }
void desktop_glReadBuffer(GLenum b) { read_buffer(b == GL_BACK && bound_read ? GL_COLOR_ATTACHMENT0 : b); }

static void slow_call(const char *what, u64 since) {
    static const bool on = getenv("TORONJA_GL_TIMES");
    const u64 ms = armTicksToNs(armGetSystemTick() - since) / 1000000;
    if (on && ms >= 20) printf("[gl times] %.2f s: %s, %llu ms\n", GetTickCount64() % 1000000 / 1e3, what, (unsigned long long)ms), fflush(stdout);
}
int gladLoadGL() {
    bool all = true;
#define X(name, type) all &= (desktop_##name = gl_function<type>(#name)) != nullptr;
    TORONJA_GL(X)
#undef X
    bind_framebuffer = gl_function<PFNGLBINDFRAMEBUFFERPROC>("glBindFramebuffer");
    draw_buffer = gl_function<PFNGLDRAWBUFFERPROC>("glDrawBuffer");
    read_buffer = gl_function<PFNGLREADBUFFERPROC>("glReadBuffer");
    if (!all || !bind_framebuffer || !draw_buffer || !read_buffer) return 0;
    if (static bool once; getenv("TORONJA_NEW_SHADERS") && !once) {  // (for tests: none is one the driver has made before)
        once = true;
        static const auto made = desktop_glCreateShaderProgramv;
        desktop_glCreateShaderProgramv = [](GLenum type, GLsizei, const GLchar *const *text) -> GLuint {
            std::string s = *text;
            static const std::string line = "const float k_new_" + std::to_string(time(nullptr)) + " = 1.0;\n";
            size_t at = s.rfind("void main");
            if (at == s.npos) at = s.size();
            s.insert(at, line);
            const GLchar *p = s.c_str();
            return made(type, 1, &p);
        };
    }
    if (static bool once; getenv("TORONJA_GL_TIMES") && !once) {  // (for tests: the draws the driver took its time over, making code for them)
        once = true;
        static const auto elements = desktop_glDrawElementsBaseVertex;
        static const auto arrays = desktop_glDrawArrays;
        desktop_glDrawElementsBaseVertex = [](GLenum m, GLsizei n, GLenum t, const void *p, GLint b) {
            const u64 t0 = armGetSystemTick();
            elements(m, n, t, p, b), slow_call("a draw", t0);
        };
        desktop_glDrawArrays = [](GLenum m, GLint a, GLsizei n) {
            const u64 t0 = armGetSystemTick();
            arrays(m, a, n), slow_call("a draw without indices", t0);
        };
    }
    surface_fbo = surface_tex = 0;  // (another context's)
    desktop_glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return 1;
}

EGLDisplay eglGetDisplay(EGLNativeDisplayType) { return start_gl() ? (EGLDisplay)1 : EGL_NO_DISPLAY; }
EGLBoolean eglInitialize(EGLDisplay, EGLint *, EGLint *) { return start_gl(); }
EGLBoolean eglTerminate(EGLDisplay) { return EGL_TRUE; }
EGLBoolean eglBindAPI(EGLenum) { return EGL_TRUE; }
EGLBoolean eglReleaseThread() { return EGL_TRUE; }
const char *eglQueryString(EGLDisplay, EGLint) { return "WGL"; }
EGLBoolean eglChooseConfig(EGLDisplay, const EGLint *, EGLConfig *c, EGLint, EGLint *n) { return *c = (EGLConfig)1, *n = 1, EGL_TRUE; }
EGLContext eglCreateContext(EGLDisplay, EGLConfig, EGLContext share, const EGLint *a) {
    int major = 4, minor = 3, flags = 0;
    for (; a && *a != EGL_NONE; a += 2) {
        if (*a == EGL_CONTEXT_MAJOR_VERSION_KHR) major = a[1];
        if (*a == EGL_CONTEXT_MINOR_VERSION_KHR) minor = a[1];
        if (*a == EGL_CONTEXT_FLAGS_KHR) flags = a[1] & 1;
    }
    const int want[] = {0x2091, major, 0x2092, minor, 0x2094, flags, 0x9126, 1, 0};  // (a core profile)
    const HGLRC c = start_gl() ? create_attribs(GetDC(aside), (HGLRC)share, want) : nullptr;
    if (!c) egl_error = (EGLint)GetLastError();
    return c;
}
EGLBoolean eglDestroyContext(EGLDisplay, EGLContext c) { return wglDeleteContext((HGLRC)c); }
EGLContext eglGetCurrentContext() { return wglGetCurrentContext(); }
EGLSurface eglCreateWindowSurface(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *) {
    on_window([] {
        RECT r;
        GetClientRect(window, &r);
        pictured = false;
        // (disabled: the mouse is the parent's)
        pane = CreateWindowExW(WS_EX_NOPARENTNOTIFY, L"ToronjaLoaderPicture", L"", WS_CHILD | WS_DISABLED | WS_VISIBLE, 0, 0, r.right, r.bottom, window, nullptr, GetModuleHandleW(nullptr), nullptr);
        PIXELFORMATDESCRIPTOR d = {};
        const HDC dc = pane_dc = GetDC(pane);
        DescribePixelFormat(dc, pixel_format, sizeof d, &d);
        SetPixelFormat(dc, pixel_format, &d);
    });
    return pane;
}
EGLBoolean eglDestroySurface(EGLDisplay, EGLSurface s) {
    on_window([s] { DestroyWindow((HWND)s), pane = nullptr, InvalidateRect(window, nullptr, FALSE); });
    return EGL_TRUE;
}
EGLBoolean eglQuerySurface(EGLDisplay, EGLSurface, EGLint what, EGLint *v) { return *v = what == EGL_WIDTH ? desktop::want_w : desktop::want_h, EGL_TRUE; }
EGLBoolean eglMakeCurrent(EGLDisplay, EGLSurface s, EGLSurface, EGLContext c) {
    if (!c) return wglMakeCurrent(nullptr, nullptr);
    const BOOL ok = wglMakeCurrent(s ? pane_dc : GetDC(aside), (HGLRC)c);
    if (!ok) egl_error = (EGLint)GetLastError();
    return ok;
}
EGLBoolean eglSwapInterval(EGLDisplay, EGLint n) { return swap_interval ? swap_interval(n) : EGL_FALSE; }
EGLBoolean eglSwapBuffers(EGLDisplay, EGLSurface s) {
    RECT r;
    GetClientRect((HWND)s, &r);
    const int w = inside_w, h = inside_h, x = (r.right - w) / 2, y = (r.bottom - h) / 2;
    const GLuint draw = bound_draw, read = bound_read;
    const GLboolean cut = glIsEnabled(GL_SCISSOR_TEST);
    if (cut) glDisable(GL_SCISSOR_TEST);
    bind_framebuffer(GL_READ_FRAMEBUFFER, surface_fbo), bind_framebuffer(GL_DRAW_FRAMEBUFFER, 0);
    if (x || y) {
        GLfloat was[4];
        GLboolean mask[4];
        glGetFloatv(GL_COLOR_CLEAR_VALUE, was), glGetBooleanv(GL_COLOR_WRITEMASK, mask);
        glClearColor(0, 0, 0, 1), glColorMask(1, 1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glClearColor(was[0], was[1], was[2], was[3]), glColorMask(mask[0], mask[1], mask[2], mask[3]);
    }
    glBlitFramebuffer(0, 0, surface_w, surface_h, x, y, x + w, y + h, GL_COLOR_BUFFER_BIT, w == surface_w && h == surface_h ? GL_NEAREST : GL_LINEAR);
    const u64 t0 = armGetSystemTick();
    const BOOL ok = SwapBuffers(pane_dc);  // (asked for once: each GetDC of it took another of the system's objects, and the swaps got slower and slower)
    pictured = true;
    slow_call("the swap", t0);
    bind_framebuffer(GL_READ_FRAMEBUFFER, read), bind_framebuffer(GL_DRAW_FRAMEBUFFER, draw);
    if (cut) glEnable(GL_SCISSOR_TEST);
    return ok;
}
EGLint eglGetError() { return egl_error; }

// the display's last VBlank and the time between two of them, in ns of steady_clock's time; false: not known (the screen off, no desktop)
bool desktop::display_beat(int64_t *last, int64_t *period) {
    DWM_TIMING_INFO t = {};
    t.cbSize = sizeof t;
    LARGE_INTEGER f, q;
    if (FAILED(DwmGetCompositionTimingInfo(nullptr, &t)) || !t.qpcRefreshPeriod || !QueryPerformanceFrequency(&f)) return false;
    QueryPerformanceCounter(&q);
    const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    const double ns = 1e9 / (double)f.QuadPart, ago = (double)(q.QuadPart - (s64)t.qpcVBlank) * ns;
    if (std::abs(ago) > 1e9) return false;
    *last = now - (s64)ago, *period = (s64)((double)t.qpcRefreshPeriod * ns);
    return *period > 1000000;
}
void (*eglGetProcAddress(const char *name))() { return gl_function<void (*)()>(name); }

int statvfs(const char *path, struct statvfs *v) {
    ULARGE_INTEGER room;
    if (!GetDiskFreeSpaceExW(wide(path).c_str(), &room, nullptr, nullptr)) return -1;
    return v->f_bavail = room.QuadPart, v->f_frsize = 1, 0;
}
struct DIR {
    HANDLE h;
    WIN32_FIND_DATAW found;
    bool first;
    dirent e;
};
DIR *opendir(const char *path) {
    WIN32_FIND_DATAW f;
    const HANDLE h = FindFirstFileExW(wide(std::string(path) + "/*").c_str(), FindExInfoBasic, &f, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return errno = ENOENT, nullptr;
    return new DIR{h, f, true, {}};
}
dirent *readdir(DIR *d) {
    if (!d->first && !FindNextFileW(d->h, &d->found)) return nullptr;
    d->first = false, d->e.d_type = d->found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? DT_DIR : DT_REG;
    snprintf(d->e.d_name, sizeof d->e.d_name, "%s", narrow(d->found.cFileName).c_str());
    return &d->e;
}
int closedir(DIR *d) { return FindClose(d->h), delete d, 0; }

// As Unix has them: a file takes another's name whether there is one with it or not, and remove takes an empty folder too
extern "C" int __wrap_rename(const char *from, const char *to) { return MoveFileExW(wide(from).c_str(), wide(to).c_str(), MOVEFILE_REPLACE_EXISTING) ? 0 : (errno = EACCES, -1); }
extern "C" int __wrap_remove(const char *path) {
    const std::wstring p = wide(path);
    if (DeleteFileW(p.c_str()) || RemoveDirectoryW(p.c_str())) return 0;
    return errno = GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES ? ENOENT : EACCES, -1;
}

// The program's folder is where everything it keeps is (3ds-nx/...), whatever folder it was started from; TORONJA_DATA names another
static const int started = [] {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    if (wchar_t *e = wcsrchr(p, L'\\')) *e = 0;
    const wchar_t *const other = _wgetenv(L"TORONJA_DATA");
    SetCurrentDirectoryW(other ? other : p);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    return 0;
}();
#endif
