// The pictures of a game's beginning (opening.h)
#include "opening.h"

#include "archive.h"
#include "game.h"
#include "rec.h"

#include <stdlib.h>
#ifdef __SWITCH__
#include <switch.h>
#endif

#include <chrono>
#include <cmath>
#include <exception>
#include <unordered_set>

namespace gbx {
namespace {

constexpr int k_every = 20;               // frames from a look to the next
constexpr int k_most = 90 * 60 / k_every;  // looks: that long of the game
constexpr double k_seconds = 20;          // and no more than this of the player's time

// What is seen at a look: the picture, and the edges in it that have stayed where they are for a second (a title's letters, whatever moves
// behind them)
struct Seen {
    std::vector<u32> px;
    std::vector<bool> edge;
    int edges = 0, at = 0, looks = 1, tapped = 0;  // tapped: the buttons it took to get to it
    bool deaf = false;                             // START did nothing there: a list, not a title
    double score = 0;
    // (a title waits for the player, and is what comes before the lists of saves and the story)
    double worth() const { return score * (0.5 + 0.5 * std::min(looks, 24) / 24) * std::pow(0.8, tapped) * (deaf ? 0.7 : 1); }
    bool same(const Seen &o) const {  // the same page: its edges are the other's
        int n = 0;
        for (size_t i = 0; i < edge.size(); i++) n += edge[i] && o.edge[i] && !((px[i] ^ o.px[i]) & 0xffffff);
        return n * 2 > std::min(edges, o.edges);
    }
};
void look_at(Seen &s, const u32 *px, const std::vector<u8> &still, int w, int h) {
    const size_t n = (size_t)w * h;
    s.px.assign(px, px + n), s.edge.assign(n, false);
    std::unordered_set<u32> colours;
    for (size_t i = 1; i < n; i++) {
        if (still[i] < 3) continue;
        if (still[i - 1] >= 3 && i % w && ((px[i] ^ px[i - 1]) & 0xffffff)) s.edge[i] = true, s.edges++;
        colours.insert(px[i] & 0xf8f8f8);
    }
    // large letters in several colours: more of a title than a page of text, or a maker's plain name
    s.score = std::min(1.0, s.edges / (0.22 * n)) * (0.25 + 0.75 * std::min<double>((double)colours.size(), 160) / 160);
}

}  // namespace

bool opening(const char *path, const GbaOpening &o, bool translate) {
    using Clock = std::chrono::steady_clock;
    std::string err;
    const auto cart = cartridge_open(path, &err);
    Machine m;
    if (cart && o.known) {
        std::string code;
        for (int i = 0; i < 4 && cart->advance && isalnum(cart->p[0xac + i]); i++) code += (char)cart->p[0xac + i];
        o.known(o.to, code.size() == 4 ? code.c_str() : "", cart->crc);
    }
    if (!cart || !m.start(cart, {}, translate, "", &err)) return log("[opening] %s\n", err.c_str()), false;
    m.mute(true);
    const int w = m.a ? 240 : 160, h = m.a ? 160 : 144;
    const size_t n = (size_t)w * h;
    std::vector<Seen> pages;
    std::vector<u32> was(n);
    std::vector<u8> still(n);  // looks each pixel hasn't changed for
    int quiet = 0, since = 0, tapped = 0, look = 0, page = -1, asked = -1, asked_at = 0;  // (the page shown; the one START was pressed at, and when)
    const auto t0 = Clock::now();
    const auto spent = [&] { return std::chrono::duration<double>(Clock::now() - t0).count(); };
    for (; look < k_most && spent() < k_seconds; look++) {
        if (o.go_on && !o.go_on(o.to, (int)std::max(100.0 * look / k_most, 100 * spent() / k_seconds))) break;
        // (START where nothing moves for long, or the same page stays: it waits for it. Then A, for the ones that wait for that: a list of languages)
        const u32 keys = quiet >= 15 || since >= 30 ? (quiet = since = 0, tapped++ & 1 ? K_A : K_START) : 0;
        if (keys == K_START) asked = page, asked_at = look;
        for (int f = 0; f < k_every; f++) {
            m.skip(f + 1 < k_every);
            m.set_keys(f < 5 ? keys : 0);
            m.a ? gba_frame(*m.a) : gb_frame(*m.b);
        }
        const u32 *const px = m.a ? gba_picture(*m.a) : gb_picture(*m.b);
        size_t changed = 0;
        for (size_t i = 0; i < n; i++) {
            if ((px[i] ^ was[i]) & 0xffffff) changed++, still[i] = 0;
            else still[i] = (u8)std::min(still[i] + 1, 250);
        }
        memcpy(was.data(), px, n * 4);
        quiet = changed < n * 3 / 100 ? quiet + 1 : 0, since++;
        Seen s;
        look_at(s, px, still, w, h), s.at = look, s.tapped = tapped;
        if (asked >= 0 && look == asked_at + 9) pages[(size_t)asked].deaf |= page == asked, asked = -1;
        if (s.edges < (int)n / 100) continue;  // (from one to another, or nothing to see)
        const int was_at = page;
        for (page = (int)pages.size() - 1; page >= 0 && !pages[(size_t)page].same(s);) page--;
        if (page != was_at) since = 0;
        if (page < 0) {
            page = (int)pages.size(), pages.push_back(std::move(s));
        } else {
            Seen &p = pages[(size_t)page];
            p.looks++;
            if (s.score > p.score) p.score = s.score, p.edges = s.edges, p.px.swap(s.px), p.edge.swap(s.edge);
        }
    }
    m.stop();
    log("[opening] %d looks, %u pages, %.1f s\n", look, (unsigned)pages.size(), spent());

    pages.erase(std::remove_if(pages.begin(), pages.end(), [](const Seen &s) { return s.looks < 3; }), pages.end());
    std::sort(pages.begin(), pages.end(), [](const Seen &a, const Seen &b) { return a.worth() > b.worth(); });
    if (pages.size() > 8) pages.resize(8);
    if (pages.size() > 2) std::sort(pages.begin() + 1, pages.end(), [](const Seen &a, const Seen &b) { return a.at < b.at; });
    for (Seen &s : pages) {
        for (u32 &p : s.px) p |= 0xff000000u;
        log("[opening] at %.1f s, %d looks, after %d taps%s: %.3f, %.3f\n", s.at * k_every / 60.0, s.looks, s.tapped, s.deaf ? ", START did nothing" : "", s.score, s.worth());
        o.take(o.to, s.px.data(), w, h);
    }
    return true;
}

}  // namespace gbx

extern "C" bool gba_opening(const char *path, const GbaOpening *o) {
    struct Job {
        const char *path;
        const GbaOpening *o;
        bool good;
    } job{path, o, false};
    const auto run = [](void *p) {
        Job &j = *(Job *)p;
        try {
            j.good = gbx::opening(j.path, *j.o, true);
        } catch (const std::exception &x) {  // (no memory)
            gbx::log("[opening] %s\n", x.what());
        }
    };
#ifdef __SWITCH__
    // (the machines want a larger stack than the list's threads have)
    Thread t;
    if (R_SUCCEEDED(threadCreate(&t, run, &job, nullptr, 1 << 20, 0x2c, 2))) {
        if (R_SUCCEEDED(threadStart(&t))) threadWaitForExit(&t);
        threadClose(&t);
    }
#else
    run(&job);
#endif
    gbx::code_quit();
    return job.good;
}

extern "C" bool gba_archive(const char *path, char *name, int size, unsigned *crc) {
    if (!gbx::is_archive(path)) return false;
    try {
        const std::string n = gbx::archive_name(path, crc);
        snprintf(name, (size_t)size, "%s", n.c_str());
        return !n.empty();
    } catch (const std::exception &) {  // (a damaged one)
        return false;
    }
}
