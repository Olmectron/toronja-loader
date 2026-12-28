// The PC's runner, to try the machines without a console: frames, their sums, pictures, and buttons from a script.
//   gbx <file> [-f frames] [-k frame:keys,...] [-p frame,...] [-o folder] [-h every] [-i | -e | -E frames] [-w sound.wav] [-s save]
#include "../archive.h"
#include "../cable.h"
#include "../gba_exact.h"
#include "../game.h"
#include "../gb.h"
#include "../joyport.h"
#include "../session.h"

#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <map>

using namespace gbx;

void gbx::log(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    va_end(a);
}

static std::vector<u8> read_file(const std::string &p) {
    std::vector<u8> v;
    if (FILE *f = fopen(p.c_str(), "rb")) {
        fseek(f, 0, SEEK_END);
        v.resize((size_t)ftell(f));
        fseek(f, 0, SEEK_SET);
        if (fread(v.data(), 1, v.size(), f) != v.size()) v.clear();
        fclose(f);
    }
    return v;
}
static u64 sum(const void *p, size_t n, u64 h = 0xcbf29ce484222325ull) {
    const u8 *b = (const u8 *)p;
    for (; n >= 8; n -= 8, b += 8) h = (h ^ ld<u64>(b)) * 0x100000001b3ull, h ^= h >> 29;
    while (n--) h = (h ^ *b++) * 0x100000001b3ull;
    return h;
}
static void ppm(const std::string &path, const u32 *p, int w, int h) {
    FILE *f = fopen(path.c_str(), "wb");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int i = 0; i < w * h; i++) fwrite(&p[i], 1, 3, f);
    fclose(f);
}
static s64 fixed_clock() { return 1766400000; }

// -c: a second machine, interpreted, beside the translated one, and the two compared after every block
static Gba *other;
static void compare(Gba &g) {
    Gba &o = *other;
    const u32 from = o.s.c.r[15];
    static u32 last[16];
    static int nl;
    last[nl++ & 15] = from;
    const u64 now = gba_now(g);
    while (gba_now(o) < now) gba_turn(o, true);
    const ArmCpu &a = g.s.c, &b = o.s.c;
    bool same = gba_now(o) == now && a.cpsr == b.cpsr && !memcmp(a.r, b.r, sizeof a.r) && a.spsr == b.spsr && a.halted == b.halted;
    static u32 n;
    static const char *const watch = getenv("GBX_WATCH");  // a place in the outer memory, looked at after every block
    static const u32 place = watch ? (u32)strtoul(watch, nullptr, 16) : 0;
    if (same && watch) same = g.s.ewram[place] == o.s.ewram[place];
    if (same && ++n % 256 == 0) same = !memcmp(g.s.iwram, o.s.iwram, sizeof g.s.iwram) && !memcmp(g.s.ewram, o.s.ewram, sizeof g.s.ewram);
    if (same) return;
    log("[check] different after the block at %08x (frame %llu), time %llu and %llu\n", from, (unsigned long long)g.s.frames,
        (unsigned long long)now, (unsigned long long)gba_now(o));
    for (int i = 0; i < 16; i++) log("  r%-2d %08x %08x%s\n", i, a.r[i], b.r[i], a.r[i] != b.r[i] ? "  <-" : "");
    log("  cpsr %08x %08x budget %lld %lld\n  blocks before:", a.cpsr, b.cpsr, (long long)a.budget, (long long)b.budget);
    for (int i = 0; i < 16; i++) log(" %08x", last[(nl + i) & 15]);
    for (u32 i = 0; i < sizeof g.s.iwram; i++)
        if (g.s.iwram[i] != o.s.iwram[i]) { log("\n  iwram %04x: %02x %02x", i, g.s.iwram[i], o.s.iwram[i]); break; }
    for (u32 i = 0; i < sizeof g.s.ewram; i++)
        if (g.s.ewram[i] != o.s.ewram[i]) { log("\n  ewram %05x: %02x %02x", i, g.s.ewram[i], o.s.ewram[i]); break; }
    log("\n");
    rec_gba_dump(g, from, "/tmp/block.bin"), rec_gba_dump(g, from | 1, "/tmp/block.bin");
    exit(3);
}

static Gb *other_gb;
static void compare_gb(Gb &g) {
    Gb &o = *other_gb;
    static u32 last[16];
    static int nl;
    const u32 from = o.s.c.pc;
    last[nl++ & 15] = from;
    const u64 now = gb_now(g);
    while (gb_now(o) < now) gb_turn(o, true);
    const GbCpu &a = g.s.c, &b = o.s.c;
    if (gb_now(o) == now && a.pc == b.pc && a.a == b.a && a.bc == b.bc && a.de == b.de && a.hl == b.hl && a.sp == b.sp && gb_f(a) == gb_f(b) &&
        a.ime == b.ime && !memcmp(g.s.hram, o.s.hram, sizeof g.s.hram))
        return;
    log("[check] different after the block at %04x bank %x (frame %llu), time %llu and %llu\n", from, o.s.rom_hi, (unsigned long long)g.s.frames,
        (unsigned long long)now, (unsigned long long)gb_now(o));
    for (const GbCpu *c : {&a, &b})
        log("  pc %04x af %02x%02x bc %04x de %04x hl %04x sp %04x ime %d budget %lld\n", c->pc, c->a, gb_f(*c), c->bc, c->de, c->hl, c->sp, c->ime, (long long)c->budget);
    for (int i = 0; i < 16; i++) log(" %04x", last[(nl + i) & 15]);
    log("\n");
    rec_gb_dump(g, from, "/tmp/block.bin");
    exit(3);
}

// -S n: a state saved at frame n, and the 120 frames after it run twice, the second time from the state: the same both times?
static int state_test(const std::string &file, int at, const std::map<int, u32> &keys, const std::string &out, bool exact) {
    Game m;
    std::string err;
    m.files(file, out);
    if (!m.open(&err)) return fprintf(stderr, "%s\n", err.c_str()), 1;
    m.colours(0, 0);
    m.simulate(exact);
    s16 pcm[4096];
    u32 k = 0;
    u64 h[2] = {};
    for (int f = 0; f < at; f++) {
        if (auto it = keys.find(f); it != keys.end()) k = it->second;
        m.frame(k), m.audio(pcm, 2048);
    }
    if (!m.state_save(1)) return 1;
    const u32 held = k;
    for (u64 &x : h) {
        k = held;
        for (int f = 0; f < 120; f++) {
            if (auto it = keys.find(at + f); it != keys.end()) k = it->second;
            m.frame(k), m.audio(pcm, 2048);
            if (f > 1) x = sum(m.picture(), (size_t)m.w * m.h * 4, x);
            if (getenv("GBX_REGS"))
                printf("%d %d: picture %016llx memory %016llx\n", &x == h ? 1 : 2, f, (unsigned long long)sum(m.picture(), (size_t)m.w * m.h * 4),
                       (unsigned long long)(m.advance ? sum(m.a->s.iwram, 0x8000) : sum(m.b->s.wram, sizeof m.b->s.wram)));
        }
        if (&x == h && !m.state_load(1)) return 1;
    }
    printf("state %016llx %016llx %s\n", (unsigned long long)h[0], (unsigned long long)h[1], h[0] == h[1] ? "same" : "DIFFERENT");
    m.close();
    return h[0] != h[1];
}

// -W 384x216: the pictures with what is around the screen (wide.h)
// -j n: that many machines on one cable (-J file: another game for the others; -J none: no cartridge); -K the others' buttons
static int link_test(const std::string &file, const std::string &other_file, int n, int frames, int every, const std::map<int, u32> &keys, const std::map<int, u32> &others,
                     const std::vector<int> &pics, const std::string &out, bool interp) {
    std::string err;
    Machine m[4];
    Cable c;
    for (int i = 0; i < n; i++) {
        const std::string &f = i && !other_file.empty() ? other_file : file;
        auto cart = f == "none" ? cartridge_none() : i && f == file ? m[0].cart : cartridge_open(f, &err);
        if (!cart || !m[i].start(cart, {}, !interp, "", &err)) return fprintf(stderr, "%s\n", err.c_str()), 1;
        if (m[i].a) m[i].a->wall_clock = fixed_clock, c.add(m[i].a.get());
        else m[i].b->wall_clock = fixed_clock, c.add(m[i].b.get());
    }
    u32 k = 0, ko = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    u64 all[4] = {};
    // GBX_KEEP=frame: the machines as they are then, in <out>/k<n>; GBX_FROM=folder: go on from there (at that frame, GBX_AT)
    const int keep = getenv("GBX_KEEP") ? atoi(getenv("GBX_KEEP")) : -1, from = getenv("GBX_AT") ? atoi(getenv("GBX_AT")) : 0;
    if (const char *dir = getenv("GBX_FROM")) {
        c.clear();
        for (int i = 0; i < n; i++) {
            if (!m[i].set_state(file_read(std::string(dir) + "/k" + std::to_string(i)))) return fprintf(stderr, "that state isn't of this\n"), 1;
            if (m[i].a && getenv("GBX_SKEW")) gba_run_to(*m[i].a, gba_now(*m[i].a) + (u64)(i * atoi(getenv("GBX_SKEW"))));
            m[i].a ? c.add(m[i].a.get()) : c.add(m[i].b.get());
        }
    }
    for (int i = 0; i < n && getenv("GBX_EXACT"); i++)
        if (m[i].a) gba_exact(*m[i].a, true);
    for (int f = from; f < frames; f++) {
        if (f == keep)
            for (int i = 0; i < n; i++) {
                const std::vector<u8> v = m[i].state();
                file_write(out + "/k" + std::to_string(i), {{v.data(), v.size()}});
            }
        if (auto it = keys.find(f); it != keys.end()) k = it->second;
        if (auto it = others.find(f); it != others.end()) ko = it->second;
        for (int i = 0; i < n; i++) m[i].set_keys(i ? ko : k);
        if (getenv("GBX_PCS")) {
            std::string t = "[p] " + std::to_string(f);
            for (int k = 0; k < 14; k++) {
                c.run(c.at + c.frame() / 14);
                for (int i = 0; i < n; i++) { char b[16]; snprintf(b, sizeof b, i ? "%x " : " %x/", m[i].a->s.c.r[15] & 0xffffff); t += b; }
            }
            log("%s\n", t.c_str());
        } else
        c.run(c.at + c.frame());
        for (int i = 0; i < n; i++) all[i] = (all[i] ^ m[i].sum()) * 0x9e3779b97f4a7c15ull;
        if (every && (f + 1) % every == 0) {
            printf("frame %d", f + 1);
            for (int i = 0; i < n; i++) printf(" %016llx", (unsigned long long)all[i]);
            printf("\n");
        }
        if (std::find(pics.begin(), pics.end(), f) == pics.end()) continue;
        for (int i = 0; i < n && c.advance(); i++) {
            const u8 *io = m[i].a->s.io;
            log("[link] %d: frame %d rcnt %04x siocnt %04x out %04x in %04x %04x ie %04x\n", i, f, ld<u16>(io + 0x134), ld<u16>(io + 0x128), ld<u16>(io + 0x12a),
                ld<u16>(io + 0x120), ld<u16>(io + 0x122), m[i].a->s.ie);
        }
        const int w = c.advance() ? 240 : 160, h = c.advance() ? 160 : 144;
        std::vector<u32> px((size_t)(w * n * h));
        for (int i = 0; i < n; i++)
            for (int y = 0; y < h; y++) memcpy(&px[(size_t)(y * w * n + i * w)], (m[i].a ? gba_picture(*m[i].a) : gb_picture(*m[i].b)) + y * w, (size_t)w * 4);
        char name[64];
        snprintf(name, sizeof name, "/f%05d.ppm", f);
        ppm(out + name, px.data(), w * n, h);
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    log("[pc] %d frames of %d machines: %.2f ms each\n", frames, n, ((t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6) / frames);
    c.clear();
    for (int i = n; i--;) m[i].stop();
    return 0;
}

// -R host|join: a session with other programs on this PC (localplay_pc.cpp); -R gamecube: a GameCube's side, which sends the program of the
// file to whoever comes with no cartridge, then talks to it. Buttons go by the frames run
static int session_test(const std::string &file, const std::string &how, int frames, int every, const std::map<int, u32> &keys, const std::vector<int> &pics,
                        const std::string &out, bool interp) {
    std::string err;
    Game g;
    if (file == "none") g.files_none(out);
    else g.files(file, out);
    if (!g.open(&err, !interp)) return fprintf(stderr, "%s\n", err.c_str()), 1;
    if (g.a) g.a->wall_clock = fixed_clock;
    else g.b->wall_clock = fixed_clock;
    Session s(g, [&](u32 crc, u32 size, const std::string &path, double most) { return cartridge_find(out, crc, size, path, most); }, how == "host" ? "Ana" : std::string("Beto ") + (getenv("GBX_ADDR") ? getenv("GBX_ADDR") : ""));
    if (getenv("GBX_SEATS")) s.split(atoi(getenv("GBX_SEATS")));
    if (how != "split" && !s.open(Net::NETWORK)) return fprintf(stderr, "no link\n"), 1;
    if (how == "host") s.host();
    static s16 pcm[8192];
    u32 k = 0;
    int f = 0, waits = 0, lone = 0;
    const int want = getenv("GBX_PLAYERS") ? atoi(getenv("GBX_PLAYERS")) : 2;
    const int alone = getenv("GBX_ALONE") ? atoi(getenv("GBX_ALONE")) : 1;
    const bool pace = getenv("GBX_PACE") != nullptr;
    const double t0 = net_seconds();
    double due = t0, began = 0;
    while (f < frames && net_seconds() - t0 < (getenv("GBX_SECONDS") ? atoi(getenv("GBX_SECONDS")) : 90)) {
        if (how == "join" && !s.remote() && !lone) {
            for (const Net::Room &r : s.rooms())
                if (!s.remote()) printf("room: %s, %s, %u of %u\n", r.name.c_str(), r.what.c_str(), r.players, r.most), s.join(r);
        }
        if (const std::string t = s.said(); !t.empty()) printf("%d: %s [%s]\n", f, t.c_str(), s.about().c_str());
        if (!s.linked()) {
            s.poll();
            if (!f) {
                usleep(2000);
                continue;
            }
            // the other left: our machine goes on alone
            if (auto it = keys.find(f + ++lone); it != keys.end()) k = it->second;
            g.frame(k, true), g.audio(pcm, 4096);
            if (lone % 300 == 0) printf("alone %d %016llx\n", lone, (unsigned long long)g.sum());
            if (lone == alone) break;
            continue;
        }
        if (!s.gamecube() && s.players() < want && !f && how != "split") {
            s.poll(), usleep(1000);
            continue;
        }
        if (auto it = keys.find(f); it != keys.end()) k = it->second;
        int n;
        u32 all[4] = {k, k & (u32)-(f / 40 & 1), k & (u32)-(f / 50 & 1), 0};
        const int ran = s.step(all, pcm, 4096, &n);
        if (ran && !began) began = net_seconds();
        f += ran, waits += !ran && f;
        if (ran && every && f % every == 0) printf("frame %d %016llx delay %d\n", f, (unsigned long long)g.sum(), s.delay());
        if (ran && std::find(pics.begin(), pics.end(), f) != pics.end()) {
            char name[64];
            snprintf(name, sizeof name, "/%s%05d.ppm", how.c_str(), f);
            std::vector<u32> px((size_t)g.w * g.h * s.seats());
            for (int i = 0; i < s.seats(); i++)
                for (int y = 0; y < g.h; y++) memcpy(&px[(size_t)(y * s.seats() + i) * g.w], (s.seat(i).a ? gba_picture(*s.seat(i).a) : gb_picture(*s.seat(i).b)) + y * g.w, g.w * 4);
            ppm(out + name, px.data(), g.w * s.seats(), g.h);
        }
        if (pace) {
            due = std::max(due + 1 / 60.0, net_seconds() - 0.05);
            const double left = due - net_seconds();
            if (left > 0) usleep((useconds_t)(left * 1e6));
        }
    }
    printf("%s: %d frames, %.1f a second, %d waits\n", how.c_str(), f, f / (net_seconds() - began), waits);
    s.end();
    g.close();
    return 0;
}
// -R auto: as at a console, with nothing done by hand: the game goes on at its own pace, and is linked when it asks to be (Session::tend).
// Keys and pictures by the display's pictures, not the machine's frames. GBX_WAIT: seconds before it starts. GBX_LEAVE: when the player leaves.
// GBX_MENU=from,to,ms: the menu open between those pictures, one in 20 of them that much longer (it is drawn)
static int auto_test(const std::string &file, int frames, const std::map<int, u32> &keys, const std::vector<int> &pics, const std::string &out) {
    std::string err;
    Game g;
    auto env = [](const char *n, int other) { return getenv(n) ? atoi(getenv(n)) : other; };
    if (file == "none") g.files_none(out);
    else g.files(file, out);
    usleep((useconds_t)env("GBX_WAIT", 0) * 1000);
    if (!g.open(&err)) return fprintf(stderr, "%s\n", err.c_str()), 1;
    const int me = env("GBX_ADDR", 1), leave = env("GBX_LEAVE", -1), hand = env("GBX_HAND", 0);  // (by hand, 1: makes a room; 2: goes to the first one)
    const int way = env("GBX_WAY", Net::NETWORK);  // (1: the local wireless, as localplay_pc.cpp imitates it)
    Session s(g, [&](u32 crc, u32 size, const std::string &path, double most) { return cartridge_find(out, crc, size, path, most); }, "Player " + std::to_string(me));
    int menu_from = -1, menu_to = -1, menu_ms = 0;
    if (const char *m = getenv("GBX_MENU")) sscanf(m, "%d,%d,%d", &menu_from, &menu_to, &menu_ms);
    static s16 pcm[8192];
    u32 k = 0;
    int ran = 0, linked = 0, longest = 0, still = 0;
    bool was = false;
    const double t0 = net_seconds();
    double due = t0, slow = 0;
    for (int f = 0; f < frames; f++) {
        const double a = net_seconds();
        if (auto it = keys.find(f); it != keys.end()) k = it->second;
        if (const std::string t = s.said(); !t.empty()) printf("%d %.1f: %s [%s]\n", f, a - t0, t.c_str(), s.about().c_str());
        if (f == leave) s.bar(), s.leave(), printf("%d: left by hand\n", f);
        if (hand && f == 1 && !(s.open(way) && (hand == 2 || s.host()))) printf("no room\n");
        if (hand == 2 && s.looking())
            if (const auto r = s.rooms(); !r.empty()) printf("%d: by hand to %s's\n", f, r[0].name.c_str()), s.join(r[0]);
        if (!s.linked()) s.poll();
        s.tend(true, way);
        if (g.a && getenv("GBX_PORT") && f % 50 == 0)
            printf("%d: port %04x %04x ie %04x, waits %d\n", f, ld<u16>(g.a->s.io + 0x134), ld<u16>(g.a->s.io + 0x128), g.a->s.ie, gba_waits(*g.a));
        if (s.linked() != was) was = s.linked(), printf("%d %.1f: %s\n", f, a - t0, was ? "linked" : "alone");
        int n = 0, r = 1;
        const bool menu = f >= menu_from && f < menu_to && s.linked();
        const u32 none = 0;
        if (menu && f % 20 == 0) usleep((useconds_t)menu_ms * 1000);
        if (f == menu_from || f == menu_to || (f == menu_to + 300 && menu_ms)) printf("%d: %s, buttons %d ahead\n", f, f == menu_from ? "the menu opens" : f == menu_to ? "the menu closes" : "5 s after", s.delay());
        if (s.linked()) r = s.step(menu ? &none : &k, pcm, 4096, &n, menu && !getenv("GBX_MENU_OLD")), linked += r;
        else g.frame(k), g.audio(pcm, 4096);
        ran += r, still = r ? 0 : still + 1, longest = std::max(longest, still);
        if (std::find(pics.begin(), pics.end(), f) != pics.end()) {
            char name[64];
            snprintf(name, sizeof name, "/p%d-%05d.ppm", me, f);
            ppm(out + name, g.a ? gba_picture(*g.a) : gb_picture(*g.b), g.w, g.h);
        }
        slow = std::max(slow, net_seconds() - a);
        due = std::max(due + 1 / 60.0, net_seconds() - 0.05);
        const double left = due - net_seconds();
        if (left > 0) usleep((useconds_t)(left * 1e6));
    }
    printf("auto: %d pictures, %d frames, %d of them linked; still %d at most, %.0f ms the slowest; %s\n", frames, ran, linked, longest, slow * 1000, s.about().c_str());
    s.end();
    g.close();
    return 0;
}
// -R wants: what the game wants of its port (Wants), and from when, at full speed
static int wants_test(const std::string &file, int frames, const std::map<int, u32> &keys, const std::string &out) {
    std::string err;
    Game g;
    g.files(file, out);
    if (!g.open(&err)) return fprintf(stderr, "%s\n", err.c_str()), 1;
    Wants w;
    static s16 pcm[8192];
    int was = 0;
    u32 k = 0;
    for (int f = 0; f < frames; f++) {
        if (auto it = keys.find(f); it != keys.end()) k = it->second;
        w.look(g, f / 60.0);
        const int now = w.now(f / 60.0, g.advance), is = now == Wants::LISTEN && w.of_late() ? 3 : now;
        static const char *const k_is[] = {"nothing", "listens", "asks", "listens of late"};
        if (is != was) was = is, printf("%d %s%s\n", f, k_is[is], g.advance && w.joy ? " (a GameCube)" : "");
        g.frame(k), g.audio(pcm, 4096);
    }
    g.close();
    return 0;
}
static int gamecube_test(const std::string &file, int frames, const std::string &out) {
    JoyPorts j;
    if (!j.open("GameCube", getenv("GBX_WAY") ? atoi(getenv("GBX_WAY")) : Net::NETWORK, 2, out.c_str())) return fprintf(stderr, "no link\n"), 1;
    std::vector<u8> prog = read_file(file);
    prog.resize((prog.size() + 7) & ~(size_t)7);
    const double t0 = net_seconds();
    u64 t = 0;
    int f = 0, step = 0, good = 0, bad = 0;
    size_t at = 0;
    u32 key = 0, seen = 0;
    while (f < frames && net_seconds() - t0 < 60) {
        const u64 end = (u64)(f + 1) * 279900;
        // (a command takes about its bits' time)
        for (; j.there(1) && t < end; t += 6000) {
            u8 in[5] = {}, o[5] = {};
            auto word = [&](u32 v) { o[0] = 0x15, st<u32>(o + 1, v); return j.command(1, t, o, 5, in); };
            // (as strict as the library the games have: any other status, and it begins again)
            auto must = [&](u32 is, u32 be) { if (is != be) printf("step %d, word %d: %02x and not %02x\n", step, (int)at / 4, is, be), at = 0, step = 0, bad++; return is == be; };
            if (step == 0) {  // is it ready?
                const int n = j.command(1, t, o, 1, in);
                if (n != 3 || in[1] != 4 || !(in[2] & 0x10)) continue;
                o[0] = 0xff, t += 6000, j.command(1, t, o, 1, in);
                if (!must(in[2], 0x08)) continue;
                o[0] = 0, t += 6000, j.command(1, t, o, 1, in);
                if (must(in[2], 0x18)) step = prog.empty() ? 5 : 1, printf("ready at %d\n", f);
            } else if (step == 1) {
                o[0] = 0x14;
                if (j.command(1, t, o, 1, in) == 5 && ld<u32>(in)) key = ld<u32>(in) ^ 0x6f646573, step = 2;
            } else if (step == 2) {
                const u32 n = (u32)(prog.size() - 0x200) >> 3;
                u32 v = (n & 0x7f) | (n & 0x3f80) << 1 | (n & 0x4000) << 2 | 0x380000;
                v |= (v + (v >> 8) + (v >> 16)) << 24 | 0x80808080;
                word(v ^ (v & 0x200 ? 0x6f646573 : 0x6177614b)), step = 3;
            } else if (step == 3) {
                u32 v = ld<u32>(prog.data() + at);
                if (at >= 0xc0) key = key * 0x6177614b + 1, v ^= key ^ (0u - ((u32)at + 0x02000000)) ^ 0x20796220;
                word(v);
                if (!must(in[0] & 0x30, 0x20 | (at & 4) << 2)) continue;
                at += 4;
                if (at == prog.size()) step = 4;
            } else if (step == 4) {
                word(0x12345678), t += 6000, o[0] = 0x14, j.command(1, t, o, 1, in);
                if (must(ld<u32>(in), ld<u32>(prog.data() + 0x1f8) * ld<u32>(prog.data() + 0x1fc))) step = 5, printf("sent at %d\n", f);
            } else if (step == 5) {  // the program gives back each word plus one, and its buttons above
                if (word(++seen) == 1) t += 60000, o[0] = 0x14, step = 6;
                else t += 20000;
            } else if (j.command(1, t, (o[0] = 0x14, o), 1, in) == 5) {
                ((ld<u32>(in) & 0xffff) == (seen & 0xffff) + 1 ? good : bad)++, step = 5;
                static u32 was;
                if (ld<u32>(in) >> 16 != was) was = ld<u32>(in) >> 16, printf("buttons %03x at %d\n", was, f);
            } else {
                step = 5, bad++;
            }
        }
        t = std::max(t, end);
        j.field(t);
        if (const std::string s = j.said(); !s.empty()) printf("%s\n", s.c_str());
        if (j.there(1)) f++;
        else if (f) break;
        else t = 0;
        usleep(getenv("GBX_PACE") ? 16600 : 1500);
    }
    printf("gamecube: %d frames, %d answers right, %d not\n", f, good, bad);
    j.close();
    return 0;
}

// The same game twice, one of them stopped at any moment within its frames: nothing may come of it, or two consoles wouldn't stay the same
static int parts_test(const std::string &file, const std::string &out, int frames, const std::map<int, u32> &keys, bool interp) {
    rec_strict = true;
    Game one, two;
    std::string err;
    for (Game *g : {&one, &two}) {
        g->files(file, out);
        if (!g->open(&err, !interp)) return fprintf(stderr, "%s\n", err.c_str()), 1;
        g->a ? g->a->wall_clock = fixed_clock : g->b->wall_clock = fixed_clock, g->skip(true);
    }
    u32 k = 0, r = 12345;
    u64 t[2] = {one.a ? gba_now(*one.a) : gb_now(*one.b), two.a ? gba_now(*two.a) : gb_now(*two.b)};
    const u32 frame = one.a ? 280896 : 70224;
    static s16 none[8192];
    for (int f = 0; f < frames; f++) {
        if (auto i = keys.find(f); i != keys.end()) k = i->second;
        one.set_keys(k), two.set_keys(k);
        t[0] += frame, t[1] += frame;
        one.a ? gba_run_to(*one.a, t[0]) : gb_run_to(*one.b, t[0]);
        for (u64 at = t[1] - frame; at < t[1];) {
            r = r * 1103515245 + 12345, at = std::min(at + (r >> 16) % 9000, t[1]);
            two.a ? gba_run_to(*two.a, at) : gb_run_to(*two.b, at);
        }
        one.audio(none, 4096), two.audio(none, 4096);
        if (one.sum() != two.sum()) return printf("DIFFERENT at frame %d\n", f), 1;
    }
    printf("the same, %d frames\n", frames);
    return 0;
}

int main(int argc, char **argv) {
    std::string file, out = ".", wav, save_path, learned;
    int frames = 600, every = 0, wide_w = 0, wide_h = 0;
    std::unique_ptr<Wide> wide;
    bool interp = false, check = false, exact = false;
    int state_at = 0, turn = 0, linked = 0;
    std::string other_file, role;
    std::map<int, u32> keys, others;
    std::vector<int> pics;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        auto next = [&] { return i + 1 < argc ? argv[++i] : ""; };
        if (a == "-f") frames = atoi(next());
        else if (a == "-h") every = atoi(next());
        else if (a == "-i") interp = true;
        else if (a == "-e") exact = interp = true;  // (as the console, a cycle at a time)
        else if (a == "-L") x_loops = false;
        else if (a == "-E") turn = atoi(next());  // (that way and back every so many frames)
        else if (a == "-T") cable_threads(atoi(next()));
        else if (a == "-W") sscanf(next(), "%dx%d", &wide_w, &wide_h);
        else if (a == "-j") linked = atoi(next());
        else if (a == "-R") role = next();
        else if (a == "-J") other_file = next();
        else if (a == "-S") state_at = atoi(next());
        else if (a == "-c") check = rec_strict = true;
        else if (a == "-x") rec_strict = true;  // (the sums of a run must be the interpreter's)
        else if (a == "-o") out = next();
        else if (a == "-w") wav = next();
        else if (a == "-s") save_path = next();
        else if (a == "-l") learned = next();
        else if (a == "-p") {
            for (const char *s = next(); *s;) {
                char *e;
                const int from = (int)strtol(s, &e, 10);
                if (*e == '+') {  // every n
                    const int n = (int)strtol(e + 1, &e, 10);
                    for (int k = from; k < frames; k += n) pics.push_back(k);
                } else pics.push_back(from);
                s = *e ? e + 1 : e;
            }
        } else if (a == "-k" || a == "-K") {  // 100:S,110:  (A B s S r l u d R L; a frame's keys last until the next entry)
            for (const char *s = next(); *s;) {
                char *e;
                const int at = (int)strtol(s, &e, 10);
                u32 k = 0;
                if (*e == ':') e++;
                for (; *e && *e != ','; e++) {
                    const char *c = strchr("ABsSrludRL", *e);
                    if (c) k |= 1u << (c - "ABsSrludRL");
                }
                (a == "-k" ? keys : others)[at] = k;
                s = *e ? e + 1 : e;
            }
        } else file = a;
    }
    if (role == "parts") return parts_test(file, out, frames, keys, interp);
    if (role == "wants") return wants_test(file, frames, keys, out);
    if (role == "auto") return auto_test(file, frames, keys, pics, out);
    if (role == "gamecube") return gamecube_test(file, frames, out);
    if (!role.empty()) return session_test(file, role, frames, every, keys, pics, out, interp);
    if (linked) return link_test(file, other_file, linked, frames, every, keys, others, pics, out, interp);
    if (state_at) return state_test(file, state_at, keys, out, exact);
    std::vector<u8> bytes;
    std::string why;
    if (!is_archive(file)) bytes = read_file(file);
    else if (!archive_read(file, bytes, &why)) fprintf(stderr, "%s\n", why.c_str());
    // (the machines want it at a multiple of 1024)
    struct { u8 *p; size_t n; u8 *data() const { return p; } size_t size() const { return n; } u8 operator[](size_t i) const { return p[i]; } } rom;
    rom.n = bytes.size(), rom.p = (u8 *)aligned_alloc(4096, (rom.n + 8191) & ~(size_t)4095);
    memset(rom.p, 0, (rom.n + 8191) & ~(size_t)4095), memcpy(rom.p, bytes.data(), rom.n);
    if (rom.size() < 0x150) return fprintf(stderr, "can't read %s\n", file.c_str()), 1;
    const bool advance = rom.size() > 0xb2 && rom[0xb2] == 0x96;
    std::vector<s16> sound;
    u64 all = 0;
    int w, h;
    static Gba g;
    static Gb b;
    if (advance) {
        w = 240, h = 160;
        g.wall_clock = fixed_clock;
        const u16 waits = gba_probe_waits(rom.data(), (u32)rom.size());
        log("[pc] waits %04x\n", waits);
        gba_init(g, rom.data(), (u32)rom.size(), waits);
        const std::vector<u8> sv = read_file(save_path);
        gba_save_set(g, sv);
        if (!interp) rec_gba_open(g, learned);
        gba_exact(g, exact);
        if (check) {
            other = new Gba();
            other->wall_clock = fixed_clock;
            gba_init(*other, rom.data(), (u32)rom.size(), waits);
            gba_save_set(*other, sv);
            other->skip_picture = true;
            g.after = compare;
        }
    } else {
        w = 160, h = 144;
        b.wall_clock = fixed_clock;
        if (!gb_init(b, rom.data(), (u32)rom.size())) return 1;
        const std::vector<u8> sv = read_file(save_path);
        gb_save_set(b, sv);
        if (!interp) rec_gb_open(b, learned);
        if (check) {
            other_gb = new Gb();
            other_gb->wall_clock = fixed_clock;
            gb_init(*other_gb, rom.data(), (u32)rom.size());
            gb_save_set(*other_gb, sv);
            other_gb->skip_picture = true;
            b.after = compare_gb;
        }
    }
    if (wide_w) wide = std::make_unique<Wide>(w, h, wide_w, wide_h), g.wide = b.wide = wide.get();
    u32 k = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (int f = 0; f < frames; f++) {
        auto it = keys.find(f);
        if (it != keys.end()) k = it->second;
        const u32 *p;
        s16 pcm[4096];
        int n;
        if (advance) {
            if (turn && f % turn == turn - 1) gba_exact(g, !g.exact);
            gba_keys(g, k);
            if (other) gba_keys(*other, k);
            gba_frame(g);
            p = gba_picture(g), n = gba_audio(g, pcm, 2048);
        } else {
            gb_keys(b, k);
            if (other_gb) gb_keys(*other_gb, k);
            gb_frame(b);
            p = gb_picture(b), n = gb_audio(b, pcm, 2048);
        }
        if (static const bool port = getenv("GBX_PORT") != nullptr; port) {  // how the game leaves its port, and in how many frames it used it
            static u32 was = ~0u;
            static int from, sends, listens;
            u32 &use = advance ? g.port_use : b.port_use;
            const u32 now = advance ? (u32)ld<u16>(g.s.io + 0x134) >> 14 << 16 | (ld<u16>(g.s.io + 0x128) & 0x7003) | (g.s.ie & 0x80) << 1 : (b.s.io[2] & 0x83) | (b.s.hram[0x7f] & 8) << 5;
            auto tell = [&](int to) { printf("%d-%d %08x sends %d listens %d\n", from, to, was, sends, listens); };
            if (now != was) {
                if (f) tell(f - 1);
                was = now, from = f, sends = listens = 0;
            }
            sends += (use & PORT_SEND) != 0, listens += (use & PORT_LISTEN) != 0, use = 0;
            if (f == frames - 1) tell(f);
        }
        if (every) {
            const u64 ram = advance ? sum(g.s.iwram, sizeof g.s.iwram, sum(g.s.ewram, sizeof g.s.ewram)) : sum(b.s.wram, sizeof b.s.wram);
            all = sum(p, (size_t)w * h * 4, all ^ ram ^ sum(pcm, (size_t)n * 4));
            if ((f + 1) % every == 0) printf("frame %d %016llx\n", f + 1, (unsigned long long)all);
        }
        if (wav.size()) sound.insert(sound.end(), pcm, pcm + n * 2);
        if (std::find(pics.begin(), pics.end(), f) != pics.end()) {
            char name[64];
            snprintf(name, sizeof name, "/f%05d.ppm", f);
            if (wide) ppm(out + name, wide->picture(), wide->w, wide->h);
            else ppm(out + name, p, w, h);
        }
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    const double sec = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    log("[pc] %d frames in %.2f s: %.2f ms each, %llu instructions interpreted\n", frames, sec, sec * 1000 / frames,
        (unsigned long long)(advance ? g.n_interp : b.n_interp));
    if (!interp) advance ? rec_gba_stats(g) : rec_gb_stats(b);
    if (getenv("GBX_REGS") && !advance) {
        const GbCpu &c = b.s.c;
        log("a %02x f %02x bc %04x de %04x hl %04x sp %04x ime %d halted %d ie %02x if %02x lcdc %02x stat %02x ly %d tac %d\n", c.a, gb_f(c), c.bc, c.de, c.hl,
            c.sp, c.ime, c.halted, b.s.hram[0x7f], b.s.io[15], b.s.io[0x40], b.s.io[0x41], b.s.ly, b.s.io[7]);
        for (int i = 0; i < 40; i++) log("%04x:%02x ", c.pc, gb_rd(b, c.pc)), gb_step(b);
        log("\n");
    }
    if (getenv("GBX_REGS") && advance) {
        for (int i = 0; i < 16; i++) log("r%-2d %08x%s", i, g.s.c.r[i], i % 4 == 3 ? "\n" : "  ");
        log("cpsr %08x ie %04x if %04x ime %d halted %d dispcnt %04x\n", g.s.c.cpsr, g.s.ie, g.s.iflag, g.s.ime, g.s.c.halted, ld<u16>(g.s.io));
        for (int i = 0; i < 40; i++) log("%08x:%c ", g.s.c.r[15], g.s.c.cpsr & T_BIT ? 't' : 'a'), arm_step(g);
        log("\n");
    }
    if (!interp) advance ? rec_gba_close(g) : rec_gb_close(b);
    if (save_path.size()) {
        if (FILE *f = fopen((save_path + ".out").c_str(), "wb")) {
            const std::vector<u8> v = advance ? gba_save_get(g) : gb_save_get(b);
            fwrite(v.data(), 1, v.size(), f);
            fclose(f);
        }
    }
    if (wav.size())
        if (FILE *f = fopen(wav.c_str(), "wb")) {
            const u32 n = (u32)sound.size() * 2, rate = 48000;
            struct __attribute__((packed)) {
                char riff[4]; u32 size; char wave[8]; u32 fs; u16 fmt, ch; u32 rate, bytes; u16 align, bits; char data[4]; u32 n;
            } hd = {{'R', 'I', 'F', 'F'}, n + 36, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, 2, rate, rate * 4, 4, 16, {'d', 'a', 't', 'a'}, n};
            fwrite(&hd, 1, sizeof hd, f);
            fwrite(sound.data(), 2, sound.size(), f);
            fclose(f);
        }
}
