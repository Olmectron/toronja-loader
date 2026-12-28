#ifdef RECOMP_UNIVERSAL
#ifdef TORONJA_DESKTOP
#include "../desktop/platform.h"
#endif
#include "list_covers.h"

#include <switch.h>
#include <zlib.h>

#include <dirent.h>
#include <sys/stat.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

#include "../card.h"
#include "../direct/title.h"
#include "../gba/names.h"
#include "../gba/opening.h"
#include "fetch_switch.h"
#include "picture.h"
#include "rt.h"

namespace list_covers {
namespace {
using namespace direct;

constexpr const char *k_folder = CARD "/3ds-nx/covers", *k_none = CARD "/3ds-nx/covers/none.txt";
constexpr int k_around = 70;       // so many on each side of the cursor have theirs in memory (256 KB each)
constexpr long k_again = 30;       // days until one that the collection didn't have is asked for again
constexpr u64 k_rest = 45000;      // ms without asking after the net fails

u64 now_ms() { return armTicksToNs(armGetSystemTick()) / 1000000; }
long today() { return (long)(time(nullptr) / 86400); }
std::string stem(const std::string &p) {
    const std::string n = p.substr(p.rfind('/') + 1);
    return n.substr(0, n.rfind('.'));
}
// the pictures there are, each by its game's short name: "Some Game (USA).png" is of "some-game-usa", whoever put it there
std::map<std::string, std::string> on_card() {
    std::map<std::string, std::string> v;
    if (DIR *const d = opendir(k_folder)) {
        while (const dirent *e = readdir(d))
            if (picture::is_picture(e->d_name)) v[gbx::short_name(e->d_name)] = e->d_name;
        closedir(d);
    }
    return v;
}
bool put(const std::string &game, const std::string &bytes) {
    mkdir(k_folder, 0777);
    const std::string old = file(game), to = std::string(k_folder) + "/" + stem(game) + ".png";
    if (!write_file(to, bytes.data(), bytes.size())) return LOG("[covers] %s can't be written\n", to.c_str()), false;
    if (!old.empty() && strcasecmp(old.c_str(), to.c_str())) remove(old.c_str());
    return true;
}
// a file's sum, a part at a time
bool sum_of(const std::string &path, const std::atomic<bool> &stop, u32 &crc) {
    FILE *const f = fopen(path.c_str(), "rb");
    if (!f) return false;
    std::vector<u8> b(1 << 20);
    crc = 0;
    u64 all = 0;
    for (size_t n; !stop && all < 64u << 20 && (n = fread(b.data(), 1, b.size(), f)) > 0; all += n) crc = (u32)crc32(crc, b.data(), (uInt)n);
    const bool good = feof(f) && !stop;
    return fclose(f), good;
}

}  // namespace

std::string file(const std::string &game) {
    const auto v = on_card();
    const auto it = v.find(gbx::short_name(game));
    return it == v.end() ? "" : std::string(k_folder) + "/" + it->second;
}

bool keep(const std::string &game, const Shot &p) {
    if (p.w < 1 || p.h < 1 || p.px.size() != (size_t)p.w * p.h) return false;
    const std::string png = png_of(p.w, p.h, p.px);
    return !png.empty() && put(game, png);
}

struct Covers::In {
    enum State : u8 { ON_CARD, SHOWN, ABSENT, NOWHERE, BROKEN };  // absent: not on the card; nowhere: nor in the collection; broken: it can't be read
    struct One {
        Game game;
        State state;
        int lost = 0;  // how many times the net failed at it
    };
    struct Ready {
        int game;
        Shot picture;
    };
    std::vector<One> all;      // the thread's while it runs
    std::mutex m;
    std::vector<Ready> ready;  // for the list
    std::atomic<bool> stop{false}, done{true};
    std::atomic<int> at{0};
    std::thread thread;
    std::unique_ptr<fetch::Https> net;
    std::mutex net_m;
    std::map<std::string, std::string> lists;  // the collection's, by console: read once
    u64 rest = 0;                              // when the net may be asked again
    bool looked = false;                       // what there is on the card is known

    void show(int k, Shot &&s) {
        const std::lock_guard l(m);
        ready.push_back({k, std::move(s)});
    }
    void load(int k) {
        One &o = all[(size_t)k];
        o.state = BROKEN;  // (unless it goes well)
        const std::string path = file_of[(size_t)k];
        std::string why;
        Shot s;
        s.what = "cover";
        if (!picture::read(path, s.w, s.h, s.px, why)) return LOG("[covers] %s: %s\n", path.c_str(), why.c_str()), void();
        s.pixels = s.w <= 256 && s.h <= 256;  // (a game's own screen)
        Shot icon{"cover", k_icon_side, k_icon_side, icon_of(s, false), s.pixels};
        show(k, std::move(icon)), o.state = SHOWN;
    }
    std::vector<std::string> file_of;

    // which game a file is, as far as it says without unpacking it or reading it whole
    CoverOf known(const Game &g) {
        CoverOf of{g.console, "", 0, stem(g.path)};
        char name[256] = {};
        if (gba_archive(g.path.c_str(), name, sizeof name, &of.crc)) {
            if (name[0]) of.name = stem(name);
        } else if (g.console == CoverOf::GBA) {
            char code[5] = {};
            if (FILE *const f = fopen(g.path.c_str(), "rb")) {
                if (fseek(f, 0xAC, SEEK_SET) || fread(code, 1, 4, f) != 4) code[0] = 0;
                fclose(f);
            }
            bool good = true;
            for (int i = 0; i < 4; i++) good &= (code[i] >= 'A' && code[i] <= 'Z') || (code[i] >= '0' && code[i] <= '9');
            if (good) of.code = code;
        }
        return of;
    }
    // False: the net failed, it is to be tried later
    bool look_for(int k) {
        const Game &g = all[(size_t)k].game;
        const auto go_on = [this] { return !stop; };
        const Get get = [this](const std::string &host, const std::string &path, std::string &body, std::string &why) {
            const bool list = gbx::ends_with(path, ".dat");
            if (list)
                if (const auto it = lists.find(path); it != lists.end()) return body = it->second, 200;
            const int status = net->get(host, path, body, why);
            if (list && status == 200) lists[path] = body;
            return status;
        };
        CoverOf of = known(g);
        std::string bytes, why;
        int r = first_cover(of, get, go_on, bytes, why);
        // (a name the collection doesn't know: by the sum of the whole file, which takes longer)
        if (!r && !of.crc && !gbx::archive_file(g.path) && sum_of(g.path, stop, of.crc)) r = first_cover(of, get, go_on, bytes, why);
        if (stop) return true;
        if (r < 0) return all[(size_t)k].lost++, LOG("[covers] %s: %s\n", g.path.c_str(), why.c_str()), false;
        Shot s;
        if (r && !picture::decode(bytes, s.w, s.h, s.px)) {  // (it isn't kept: it is looked for again the next time the program starts)
            all[(size_t)k].state = BROKEN;
            return LOG("[covers] %s: its picture can't be read\n", g.path.c_str()), true;
        }
        if (!r) {
            all[(size_t)k].state = NOWHERE;
            LOG("[covers] none for %s\n", g.path.c_str());
            mkdir(k_folder, 0777);
            if (FILE *const f = fopen(k_none, "a")) fprintf(f, "%ld %s\n", today(), gbx::short_name(g.path).c_str()), fclose(f);
            return true;
        }
        if (!put(g.path, bytes)) return all[(size_t)k].state = BROKEN, true;  // (the card is full, or can't be written)
        file_of[(size_t)k] = std::string(k_folder) + "/" + stem(g.path) + ".png";
        all[(size_t)k].state = ON_CARD;
        return true;
    }
    void look() {
        looked = true;
        const auto there = on_card();
        std::map<std::string, long> none;
        if (FILE *const f = fopen(k_none, "r")) {
            char line[256], name[128];
            long day;
            while (fgets(line, sizeof line, f))
                if (sscanf(line, "%ld %127s", &day, name) == 2) none[name] = day;
            fclose(f);
        }
        file_of.assign(all.size(), "");
        for (size_t k = 0; k < all.size(); k++) {
            const std::string name = gbx::short_name(all[k].game.path);
            const auto it = there.find(name);
            const auto no = none.find(name);
            const long days = no == none.end() ? k_again : today() - no->second;
            if (it != there.end()) file_of[k] = std::string(k_folder) + "/" + it->second, all[k].state = ON_CARD;
            else all[k].state = days >= 0 && days < k_again ? NOWHERE : ABSENT;
        }
    }
    int nearest(State s, int reach) const {
        const int n = (int)all.size(), c = std::clamp((int)at, 0, std::max(n - 1, 0));
        int best = -1;  // (one that the net failed at goes after the others)
        for (int d = 0; d < n && d <= reach; d++)
            for (const int k : {c + d, c - d})
                if (k >= 0 && k < n && all[(size_t)k].state == s && (best < 0 || all[(size_t)k].lost < all[(size_t)best].lost)) best = k;
        return best;
    }
    void work(bool online) {
        if (!looked) look();
        while (!stop) {
            // the ones that went far from the cursor
            const int c = at, n = (int)all.size();
            for (int k = 0; k < n && n > 2 * k_around; k++)
                if (all[(size_t)k].state == SHOWN && std::abs(k - c) > k_around + 20) all[(size_t)k].state = ON_CARD, show(k, {});
            if (const int k = nearest(ON_CARD, k_around); k >= 0) {
                try {
                    load(k);
                } catch (const std::exception &x) {  // (no memory for one of the player's, very large)
                    LOG("[covers] %s\n", x.what());
                }
                continue;
            }
            if (const int k = online && now_ms() >= rest ? nearest(ABSENT, n) : -1; k >= 0) {
                if (!fetch::online()) {
                    rest = now_ms() + 5000;
                    continue;
                }
                if (!net) {
                    const std::lock_guard l(net_m);
                    net = std::make_unique<fetch::Https>([this] { return !stop; });
                }
                if (!look_for(k)) rest = now_ms() + k_rest;
                continue;
            }
            svcSleepThread(50000000);
        }
    }
};

Covers::Covers() : in(new In) {}
Covers::~Covers() { end(), delete in; }

void Covers::games(std::vector<Game> list) {
    end();
    in->all.clear(), in->ready.clear(), in->looked = false;
    for (Game &g : list) in->all.push_back({std::move(g), In::ABSENT});
}
void Covers::begin(bool online) {
    if (in->thread.joinable() || in->all.empty()) return;
    in->stop = false, in->done = false;
    try {
        in->thread = std::thread([this, online] {
            svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
            svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3b);
            try {
                in->work(online);
            } catch (const std::exception &x) {
                LOG("[covers] %s\n", x.what());
            }
            {
                const std::lock_guard l(in->net_m);
                in->net.reset();
            }
            in->done = true;
        });
    } catch (const std::exception &x) {  // (no thread: the list goes on without them)
        in->done = true;
        LOG("[covers] %s\n", x.what());
    }
}
void Covers::end() {
    if (!in->thread.joinable()) return;
    in->stop = true;
    const u64 began = now_ms();
    while (!in->done) {
        {
            const std::lock_guard l(in->net_m);
            if (in->net) in->net->stop();
        }
        svcSleepThread(2000000);
    }
    in->thread.join();
    if (const u64 ms = now_ms() - began; ms > 60) LOG("[covers] ended in %d ms\n", (int)ms);
}
void Covers::around(int game) {
    if (game >= 0) in->at = game;
}
bool Covers::next(int &game, Shot &picture) {
    const std::lock_guard l(in->m);
    if (in->ready.empty()) return false;
    game = in->ready.front().game, picture = std::move(in->ready.front().picture);
    return in->ready.erase(in->ready.begin()), true;
}

}  // namespace list_covers
#endif
