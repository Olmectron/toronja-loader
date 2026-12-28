// The pictures around the screens (picture.h). The builder's tool does the same with the same numbers (tools/switch/pictures.py): a picture
// gives the same places in both.
#include "picture.h"

#include <atomic>
#include <mutex>
#include <thread>

#include <dirent.h>
#include <strings.h>
#include <sys/stat.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#include "../../third_party/3dsrecomp/runtime/ext/stb_image.h"

namespace picture {
namespace {
constexpr int W = 1280, H = 720;
}  // namespace

bool is_picture(const char *n) {
    const char *e = strrchr(n, '.');
    return n[0] != '.' && e && (!strcasecmp(e, ".png") || !strcasecmp(e, ".jpg") || !strcasecmp(e, ".jpeg") || !strcasecmp(e, ".bmp"));
}
bool read(const std::string &path, int &w, int &h, std::vector<unsigned> &px, std::string &why) {
    px.clear(), w = h = 0;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return why = "the file isn't there", false;
    int n = 0;
    if (!stbi_info_from_file(f, &w, &h, &n) || w < 16 || h < 16 || (long long)w * h > 40000000) {
        why = w ? "it is too large, or too small" : "it isn't a PNG, JPEG or BMP picture";
        return fclose(f), false;
    }
    unsigned char *const src = stbi_load_from_file(f, &w, &h, &n, 4);
    fclose(f);
    if (!src) return why = "it can't be read", false;
    px.resize((size_t)w * h);
    memcpy(px.data(), src, px.size() * 4);
    return stbi_image_free(src), true;
}
bool decode(const std::string &file, int &w, int &h, std::vector<unsigned> &px) {
    const auto *const d = (const unsigned char *)file.data();
    int n = 0;
    if (!stbi_info_from_memory(d, (int)file.size(), &w, &h, &n) || w < 16 || h < 16 || (long long)w * h > 40000000) return false;
    unsigned char *const src = stbi_load_from_memory(d, (int)file.size(), &w, &h, &n, 4);
    if (!src) return false;
    px.resize((size_t)w * h);
    memcpy(px.data(), src, px.size() * 4);
    return stbi_image_free(src), true;
}

std::string folder() { return std::string(layouts::k_folder) + "/pictures"; }

std::vector<std::string> list(const std::string &game_dir) {
    std::vector<std::string> v;
    for (const std::string &d : {folder(), game_dir + "/pictures"})
        if (DIR *dp = opendir(d.c_str())) {
            while (const dirent *e = readdir(dp))
                if (is_picture(e->d_name) && std::find(v.begin(), v.end(), e->d_name) == v.end()) v.push_back(e->d_name);
            closedir(dp);
        }
    std::sort(v.begin(), v.end(), [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
    return v;
}

Picture load(const std::string &name, const std::string &game_dir) {
    Picture p;
    static unsigned count;
    p.name = name, p.serial = ++count;
    if (name.empty()) return p;
    std::string file = game_dir + "/pictures/" + name;
    struct stat st;
    if (stat(file.c_str(), &st)) file = folder() + "/" + name;
    int w, h;
    std::vector<unsigned> whole;
    if (!read(file, w, h, whole, p.why)) return p;
    const unsigned char *const src = (const unsigned char *)whole.data();
    p.px.resize((size_t)W * H);
    // the part shown: as wide or as high as the picture is, in 16:9 about its middle. Each pixel the mean of those under it, by their opacity
    const double k = std::min((double)w / W, (double)h / H), x0 = (w - W * k) / 2, y0 = (h - H * k) / 2;
    std::vector<int> from(W), to(W);
    for (int x = 0; x < W; x++) from[(size_t)x] = std::clamp((int)(x0 + x * k), 0, w - 1), to[(size_t)x] = std::clamp((int)std::ceil(x0 + (x + 1) * k - 1e-6), from[(size_t)x] + 1, w);
    for (int y = 0; y < H; y++) {
        const int a = std::clamp((int)(y0 + y * k), 0, h - 1), b = std::clamp((int)std::ceil(y0 + (y + 1) * k - 1e-6), a + 1, h);
        for (int x = 0; x < W; x++) {
            unsigned long long sum[4] = {}, count = 0;
            for (int j = a; j < b; j++)
                for (int i = from[(size_t)x]; i < to[(size_t)x]; i++) {
                    const unsigned char *s = src + ((size_t)j * w + i) * 4;
                    for (int c = 0; c < 3; c++) sum[c] += (unsigned)s[c] * s[3];
                    sum[3] += s[3], count++;
                }
            unsigned out = 0;
            if (sum[3])
                for (int c = 0; c < 3; c++) out |= (unsigned)(sum[c] / sum[3]) << 8 * c;
            const unsigned alpha = (unsigned)(sum[3] / count);
            p.clear |= alpha < 128;
            p.px[(size_t)y * W + x] = out | alpha << 24;
        }
    }
    return p;
}

std::vector<Hole> holes(const Picture &p) {
    std::vector<Hole> out;
    if (p.px.size() != (size_t)W * H) return out;
    struct Area {
        int x0, y0, x1, y1;
        long n;
    };
    std::vector<unsigned char> seen((size_t)W * H);
    std::vector<int> todo;
    // every pixel that touches this one through others `same` as it
    auto flood = [&](int at, auto same) {
        Area a{W, H, 0, 0, 0};
        todo.assign(1, at), seen[(size_t)at] = 1;
        while (!todo.empty()) {
            const int i = todo.back(), x = i % W, y = i / W;
            todo.pop_back();
            a.x0 = std::min(a.x0, x), a.y0 = std::min(a.y0, y), a.x1 = std::max(a.x1, x + 1), a.y1 = std::max(a.y1, y + 1), a.n++;
            const int next[4] = {x ? i - 1 : -1, x < W - 1 ? i + 1 : -1, y ? i - W : -1, y < H - 1 ? i + W : -1};
            for (int j : next)
                if (j >= 0 && !seen[(size_t)j] && same(j)) seen[(size_t)j] = 1, todo.push_back(j);
        }
        return a;
    };
    auto keep = [&](const Area &a, bool clear, double least, double full) {
        const int w = a.x1 - a.x0, h = a.y1 - a.y0;
        if (a.n >= least * W * H && a.n >= full * w * h && w >= 96 && h >= 96) out.push_back({{a.x0, a.y0, w, h}, clear});
    };
    if (p.clear)
        for (int i = 0; i < W * H; i++)
            if (!seen[(size_t)i] && p.px[(size_t)i] >> 24 < 128) keep(flood(i, [&](int j) { return p.px[(size_t)j] >> 24 < 128; }), true, 0.015, 0.6);
    if (out.empty()) {
        // The areas of a single colour with the shape of a screen. One is 96 pixels across or more, so one of these points is in it, at least 32
        // from its edges: the colour is taken there, not at an edge, where it may be mixed with what is beside it
        const auto near = [&](unsigned c, int j) {
            const unsigned d = p.px[(size_t)j];
            return abs((int)(c & 255) - (int)(d & 255)) <= 8 && abs((int)(c >> 8 & 255) - (int)(d >> 8 & 255)) <= 8 && abs((int)(c >> 16 & 255) - (int)(d >> 16 & 255)) <= 8;
        };
        for (int y = 32; y < H - 31; y += 32)
            for (int x = 32; x < W - 31; x += 32) {
                const int i = y * W + x;
                const unsigned c = p.px[(size_t)i];
                if (std::any_of(out.begin(), out.end(), [&](const Hole &o) { return o.r.contains(x, y); }) || !near(c, i - 31) || !near(c, i + 31) || !near(c, i - 31 * W) || !near(c, i + 31 * W)) continue;
                // the colour's stretch in each row above and below the point; the box is as wide as most of them (what is beside it may be of
                // that colour here and there, and its corners round)
                int top = y, end = y + 1;
                while (top > 0 && near(c, i - (y - top + 1) * W)) top--;
                while (end < H && near(c, i + (end - y) * W)) end++;
                std::vector<int> l((size_t)(end - top)), r(l.size());
                for (int j = top; j < end; j++) {
                    int u = x, v = x + 1;
                    while (u > 0 && near(c, j * W + u - 1)) u--;
                    while (v < W && near(c, j * W + v)) v++;
                    l[(size_t)(j - top)] = u, r[(size_t)(j - top)] = v;
                }
                std::vector<int> sl = l, sr = r;
                std::sort(sl.begin(), sl.end()), std::sort(sr.begin(), sr.end());
                Area a{sl[sl.size() / 2], y, sr[sr.size() / 2], y, 0};
                const int spare = (a.x1 - a.x0) / 10;
                const auto in = [&](int j) { return l[(size_t)(j - top)] <= a.x0 + spare && r[(size_t)(j - top)] >= a.x1 - spare; };
                while (a.y0 > top && in(a.y0 - 1)) a.y0--;
                while (a.y1 < end && in(a.y1)) a.y1++;
                for (int j = a.y0; j < a.y1; j++) a.n += std::min(r[(size_t)(j - top)], a.x1) - std::max(l[(size_t)(j - top)], a.x0);
                const int w = a.x1 - a.x0, h = a.y1 - a.y0, longer = std::max(w, h), shorter = std::min(w, h);
                if (longer * 100 >= shorter * 110 && longer * 100 <= shorter * 200 && (w < W - 8 || h < H - 8)) keep(a, false, 0.04, 0.9);
            }
    }
    std::sort(out.begin(), out.end(), [](const Hole &a, const Hole &b) { return a.r.w * a.r.h > b.r.w * b.r.h; });
    return out;
}

bool fit(layouts::Layout &l, const std::vector<Hole> &all) {
    using layouts::Rect;
    std::vector<Hole> h(all.begin(), all.begin() + (long)std::min<size_t>(all.size(), 2));
    if (h.empty()) return false;
    if (h.size() == 2 && h[1].r.w * h[1].r.h * 12 < h[0].r.w * h[0].r.h) h.pop_back();  // (a speck beside a screen's hole)
    const auto shape = [](const Rect &r) { return (double)std::max(r.w, r.h) / std::min(r.w, r.h); };
    if (h.size() == 2) {  // the top screen's first
        const Rect &a = h[0].r, &b = h[1].r;
        bool swap = false;
        if (!layouts::ds() && std::fabs(shape(a) - shape(b)) > 0.12) swap = shape(b) > shape(a);  // (it is the wider one, 5:3 and 4:3)
        else if (b.w * b.h * 100 > a.w * a.h * 85) swap = std::abs(a.y - b.y) > std::min(a.h, b.h) / 2 ? b.y < a.y : b.x < a.x;  // (about as large: the one above, or on the left)
        if (swap) std::swap(h[0], h[1]);
    }
    std::vector<layouts::Item> items;
    for (size_t i = 0; i < h.size(); i++) {
        const Rect &r = h[i].r;
        const int screen = (int)i, turn = r.h * 100 > r.w * 115 ? 3 : 0;
        double a = layouts::across(screen), b = layouts::down(screen);
        if (!screen && !layouts::ds() && shape(r) > 1.72) a = 16, b = 9;  // (a hole for a game at 16:9)
        if (turn) std::swap(a, b);
        // As large as covers the hole, when the picture goes over the screens and little of them is hidden; else as large as goes in it
        const double in = std::min(r.w / a, r.h / b), over = std::max(r.w / a, r.h / b);
        double k = in;
        if (h[i].clear && over <= in * 1.12 && a * over <= W && b * over <= H) k = over;
        int w = std::min(W, (int)std::lround(a * k)), g = std::min(H, (int)std::lround(b * k));
        if (std::abs(w - r.w) <= 3 && std::abs(g - r.h) <= 3) w = r.w, g = r.h;
        items.push_back({screen, {std::clamp(r.x + (r.w - w) / 2, 0, W - w), std::clamp(r.y + (r.h - g) / 2, 0, H - g), w, g}, 100, turn});
    }
    l.front = h[0].clear;
    l.items.reserve(layouts::MAX_ITEMS);
    l.items = items;
    return true;
}

namespace {
std::mutex show_m;
std::string wanted;
bool reading;
Picture kept[3];
int kept_n;
std::atomic<const Picture *> now{nullptr};
}  // namespace
void show(const std::string &name, const std::string &game_dir) {
    std::lock_guard<std::mutex> lk(show_m);
    if (name == wanted) return;
    wanted = name;
    if (name.empty()) return void(now = nullptr);
    if (reading) return;  // (that thread looks again when it is done)
    reading = true;
    std::thread([game_dir] {
        for (std::string of;;) {
            {
                std::lock_guard<std::mutex> lk(show_m);
                const Picture *p = now;
                if (wanted.empty() || (p && p->name == wanted) || of == wanted) return void(reading = false);
                of = wanted;
            }
            Picture p = load(of, game_dir);
            if (!p.why.empty()) fprintf(stderr, "[layout] the picture %s: %s\n", of.c_str(), p.why.c_str());
            std::lock_guard<std::mutex> lk(show_m);
            if (of != wanted) continue;
            Picture &to = kept[kept_n = (kept_n + 1) % 3];
            to = std::move(p), now = &to;
        }
    }).detach();
}
const Picture *shown() {
    const Picture *p = now;
    return p && !p->px.empty() ? p : nullptr;
}
}  // namespace picture
