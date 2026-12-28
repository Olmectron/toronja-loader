// libnx's functions on a PC (nx/switch.h) over what platform.h asks of the system.
#include <switch.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include "platform.h"

using Clock = std::chrono::steady_clock;

u64 armGetSystemTick() { return (u64)std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
void svcSleepThread(s64 ns) {
    if (ns > 0 && ns < 2000000) desktop::nap(ns);
    else if (ns > 0) std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
    else std::this_thread::yield();
}
u32 svcSetThreadPriority(u32, u32 priority) { return desktop::sooner(priority < 0x3B), 0; }
Result svcGetInfo(u64 *out, u32 what, Handle, u64) {
    u64 used, total;
    if (what == InfoType_CoreMask) return *out = (1ull << std::clamp(desktop::processors(), 1, 8)) - 1, 0;
    if (what != InfoType_UsedMemorySize && what != InfoType_TotalMemorySize) return k_not_on_a_pc;
    return desktop::memory(&used, &total), *out = what == InfoType_UsedMemorySize ? used : total, 0;
}
void svcExitThread() { abort(); }
void svcExitProcess() { desktop::again(false); }

namespace {
struct Own {
    void (*fn)(void *);
    void *arg;
    std::thread thread;
};
std::mutex making;
template <class T> T &of(void *&own) {  // (made at its first use)
    std::lock_guard<std::mutex> lk(making);
    if (!own) own = new T;
    return *(T *)own;
}
}  // namespace
Result threadCreate(Thread *t, void (*fn)(void *), void *arg, void *, size_t, int, int) { return t->own = new Own{fn, arg, {}}, 0; }
Result threadStart(Thread *t) {
    Own *o = (Own *)t->own;
    return o->thread = std::thread(o->fn, o->arg), 0;
}
Result threadWaitForExit(Thread *t) {
    if (Own *o = (Own *)t->own; o->thread.joinable()) o->thread.join();
    return 0;
}
Result threadClose(Thread *t) { return delete (Own *)t->own, t->own = nullptr, 0; }
struct Counted {
    std::mutex m;
    std::condition_variable cv;
    u64 n;
};
void semaphoreInit(Semaphore *s, u64 count) { s->own = new Counted{{}, {}, count}; }
void semaphoreSignal(Semaphore *s) {
    Counted &c = *(Counted *)s->own;
    std::lock_guard<std::mutex> lk(c.m);
    c.n++, c.cv.notify_one();
}
void semaphoreWait(Semaphore *s) {
    Counted &c = *(Counted *)s->own;
    std::unique_lock<std::mutex> lk(c.m);
    c.cv.wait(lk, [&] { return c.n > 0; });
    c.n--;
}
void mutexInit(Mutex *m) { m->own = nullptr; }
void mutexLock(Mutex *m) { of<std::mutex>(m->own).lock(); }
void mutexUnlock(Mutex *m) { of<std::mutex>(m->own).unlock(); }
void condvarInit(CondVar *c) { c->own = nullptr; }
Result condvarWait(CondVar *c, Mutex *m) {
    std::unique_lock<std::mutex> lk(of<std::mutex>(m->own), std::adopt_lock);
    of<std::condition_variable>(c->own).wait(lk);
    return lk.release(), 0;
}
Result condvarWakeAll(CondVar *c) { return of<std::condition_variable>(c->own).notify_all(), 0; }

bool appletMainLoop() { return desktop::open_window(), !desktop::closing(); }
Result appletGetDefaultDisplayResolution(s32 *w, s32 *h) {
    int a, b;
    return desktop::inside(&a, &b), *w = a, *h = b, 0;
}
Result appletSetMediaPlaybackState(bool on) { return desktop::stay_awake(on), 0; }

Result framebufferCreate(Framebuffer *f, NWindow *, u32 w, u32 h, u32, u32) {
    return desktop::open_window(), f->pixels = (u32 *)calloc((size_t)w * h, 4), f->w = w, f->h = h, 0;
}
void *framebufferBegin(Framebuffer *f, u32 *stride) { return *stride = f->w * 4, f->pixels; }
void framebufferEnd(Framebuffer *f) {
    static Clock::time_point next;
    desktop::show(f->pixels, f->w, f->h);
    const auto now = Clock::now();
    next = std::max(next + std::chrono::microseconds(16667), now);
    if (next > now) std::this_thread::sleep_until(next);
}
void framebufferClose(Framebuffer *f) { free(f->pixels), f->pixels = nullptr; }

bool padIsConnected(const PadState *p) { return p->player < 3 && (!p->player || desktop::has_input(p->player - 1)); }
void padUpdate(PadState *p) {
    if (p->player == 3) return;
    const desktop::Input in = p->player ? desktop::input_of(p->player - 1) : desktop::input();
    p->buttons_old = p->buttons_cur, p->buttons_cur = in.buttons;
    p->sticks[0] = {in.lx, in.ly}, p->sticks[1] = {in.rx, in.ry};
    constexpr int far = 16000;
    if (in.lx < -far) p->buttons_cur |= HidNpadButton_StickLLeft;
    if (in.lx > far) p->buttons_cur |= HidNpadButton_StickLRight;
    if (in.ly < -far) p->buttons_cur |= HidNpadButton_StickLDown;
    if (in.ly > far) p->buttons_cur |= HidNpadButton_StickLUp;
    if (in.rx < -far) p->buttons_cur |= HidNpadButton_StickRLeft;
    if (in.rx > far) p->buttons_cur |= HidNpadButton_StickRRight;
    if (in.ry < -far) p->buttons_cur |= HidNpadButton_StickRDown;
    if (in.ry > far) p->buttons_cur |= HidNpadButton_StickRUp;
}
size_t hidGetTouchScreenStates(HidTouchScreenState *s, size_t) {
    const desktop::Input in = desktop::input();
    memset(s, 0, sizeof *s);
    if (in.touch) s->count = 1, s->touches[0].x = in.x, s->touches[0].y = in.y;
    return 1;
}

// Nothing until the key is pressed once; from then on gravity alone, going over in a third of a second
size_t hidGetSixAxisSensorStates(HidSixAxisSensorHandle, HidSixAxisSensorState *s, size_t) {
    static bool used = false;
    static float up = 0.0f;
    static u64 last = 0;
    const bool upright = desktop::input().upright;
    if (!(used |= upright)) return 0;
    const u64 now = armGetSystemTick();
    const float step = std::min((float)(armTicksToNs(now - last) / 1e9) * 3.0f, 0.1f);
    last = now;
    up = std::clamp(up + (upright ? step : -step), 0.0f, 1.0f);
    *s = {};
    s->acceleration.y = -sinf(up * 1.5707963f), s->acceleration.z = -cosf(up * 1.5707963f);
    return 1;
}

Result audoutInitialize() { return desktop::sound_open() ? 0 : k_not_on_a_pc; }
void audoutExit() { desktop::sound_close(); }
Result audoutStartAudioOut() { return 0; }
Result audoutStopAudioOut() { return desktop::sound_close(), 0; }
Result audoutAppendAudioOutBuffer(AudioOutBuffer *b) {
    return desktop::sound_add(b, (const int16_t *)((u8 *)b->buffer + b->data_offset), b->data_size) ? 0 : k_not_on_a_pc;
}
Result audoutWaitPlayFinish(AudioOutBuffer **b, u32 *count, u64) {
    *b = (AudioOutBuffer *)desktop::sound_finished(), *count = *b != nullptr;
    if (!*b) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return *b ? 0 : k_not_on_a_pc;
}

Result swkbdCreate(SwkbdConfig *c, s32) { return *c = {}, 0; }
void swkbdConfigSetInitialText(SwkbdConfig *c, const char *s) { snprintf(c->initial, sizeof c->initial, "%s", s); }
void swkbdConfigSetGuideText(SwkbdConfig *c, const char *s) { snprintf(c->guide, sizeof c->guide, "%s", s); }
void swkbdConfigSetOkButtonText(SwkbdConfig *c, const char *s) { snprintf(c->ok, sizeof c->ok, "%s", s); }
Result swkbdShow(SwkbdConfig *c, char *out, size_t size) {
    std::string text = c->initial;
    if (!desktop::ask_text(c->guide, c->ok, c->most, c->numbers, c->password, text)) return k_not_on_a_pc;
    return snprintf(out, size, "%s", text.c_str()), 0;
}

Result setGetSystemLanguage(u64 *code) {
    const int l = desktop::language();
    return *code = l, l < 0;
}
Result psmGetBatteryChargePercentage(u32 *n) { return *n = desktop::battery(), 0; }
Result timeGetCurrentTime(TimeType, u64 *t) { return *t = time(nullptr), 0; }
Result timeToCalendarTimeWithMyRule(u64 t, TimeCalendarTime *c, TimeCalendarAdditionalInfo *i) {
    const time_t at = t;
    tm l;
    localtime_r(&at, &l);
    *c = {(u16)(l.tm_year + 1900), (u8)(l.tm_mon + 1), (u8)l.tm_mday, (u8)l.tm_hour, (u8)l.tm_min, (u8)l.tm_sec, 0};
    return *i = {}, i->offset = (s32)desktop::utc_offset(), 0;
}
void errorApplicationShow(ErrorApplicationConfig *c) { desktop::message(std::string(c->what) + "\n\n" + c->text); }
