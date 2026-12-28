// The file of fonts a DSi keeps in its internal memory for its own games. The console's is Nintendo's and isn't here: in its place, one with
// the same layout made out of the open font this project carries for the 3DS's games (third_party/open_system_archives), at the three sizes
// the games ask for. Its letters are other letters, and no game's text is measured for them
#include "dsi.h"

#include <algorithm>
#include <utility>

#if defined(DS_LIBRARY) || defined(DS_SEAT)  // (the program with the 3DS's side has it already, port/direct/system_files.cpp; and a second DS, the first's)
extern unsigned char SHARED_FONT_DATA[];
extern unsigned int SHARED_FONT_DATA_len;
#else
#include "../../third_party/open_system_archives/shared_font.app.romfs.h"
#endif

namespace ds {
namespace {

u32 le16(const u8 *p) { return p[0] | p[1] << 8; }
u32 le32(const u8 *p) { return le16(p) | le16(p + 2) << 16; }
void put16(u8 *p, u32 v) { p[0] = (u8)v, p[1] = (u8)(v >> 8); }
void put32(u8 *p, u32 v) { put16(p, v), put16(p + 2, v >> 16); }

// where the console's signature goes. dsi_swi knows it by this
constexpr char k_mark[128] = "An open font in place of the console's own, made by this program and signed by nobody";

std::vector<u8> unpack(const u8 *p, const u8 *end) {  // LZ11
    std::vector<u8> o;
    if (end - p < 4 || p[0] != 0x11) return o;
    const size_t n = le32(p) >> 8;
    o.reserve(n);
    for (p += 4; o.size() < n && p + 1 < end;) {
        const u8 flags = *p++;
        for (int i = 0; i < 8 && o.size() < n && p + 4 <= end; i++) {
            if (!(flags & (0x80 >> i))) {
                o.push_back(*p++);
                continue;
            }
            u32 len, back;
            const u32 kind = p[0] >> 4;
            if (!kind) len = ((p[0] & 15) << 4 | p[1] >> 4) + 0x11, p += 1;
            else if (kind == 1) len = ((p[0] & 15) << 12 | p[1] << 4 | p[2] >> 4) + 0x111, p += 2;
            else len = kind + 1;
            back = ((p[0] & 15) << 8 | p[1]) + 1, p += 2;
            if (back > o.size()) return {};
            while (len-- && o.size() < n) o.push_back(o[o.size() - back]);
        }
    }
    return o;
}

struct Open {  // the open font: cells of 24x30, four bits a point
    static constexpr int W = 24, H = 30;
    std::vector<u8> f;
    std::vector<std::pair<u16, u16>> letters;  // code, picture; by their codes
    std::vector<const u8 *> widths;            // of each picture: the space before it, its width, the step to the next letter
    u32 sheets = 0;
    bool load() {
        const u8 *a = SHARED_FONT_DATA, *const end = a + SHARED_FONT_DATA_len;
        static const u8 k_font[4] = {'C', 'F', 'N', 'T'};
        a = std::search(a, end, k_font, k_font + 4);  // (the archive's one file, packed: its first letters stand as they are)
        if (a == end) return false;
        f = unpack(a - 5, end);
        const size_t n = f.size();
        if (n < 0x40 || le32(&f[0x14]) != 0x464e4946) return false;
        const u32 g = le32(&f[0x24]);
        if (g + 32 > n || f[g] != W || f[g + 1] != H || le16(&f[g + 10]) != 11 || le16(&f[g + 12]) != 5 || le16(&f[g + 14]) != 1 || le16(&f[g + 16]) != 128) return false;
        sheets = le32(&f[g + 20]);
        const u32 pictures = le16(&f[g + 8]) * 5;
        if (sheets + pictures / 5 * 2048ull > n) return false;
        widths.assign(pictures, nullptr);
        for (u32 x = le32(&f[0x28]); x && x + 8 <= n; x = le32(&f[x + 4]))
            for (u32 i = le16(&f[x]), at = x + 8; i <= le16(&f[x + 2]) && i < pictures && at + 3 <= n; i++, at += 3) widths[i] = &f[at];
        for (u32 x = le32(&f[0x2c]); x && x + 14 <= n; x = le32(&f[x + 8])) {
            if (le16(&f[x + 4]) != 2) return false;  // (it has only lists of pairs)
            for (u32 i = 0, at = x + 14; i < le16(&f[x + 12]) && at + 4 <= n; i++, at += 4) {
                const u32 c = le16(&f[at]), p = le16(&f[at + 2]);
                // no more letters than the console's has, since games set memory aside for that one: these are the least used
                const bool spare = (c >= 0x2460 && c < 0x2580) || (c >= 0x3200 && c < 0x3400) || (c >= 0xff61 && c < 0xffa0);
                if (p < pictures && widths[p] && !spare) letters.push_back({(u16)c, (u16)p});
            }
        }
        std::sort(letters.begin(), letters.end());
        return !letters.empty();
    }
    void picture(u32 p, u8 to[H][W]) const {
        const u8 *s = &f[sheets + p / 5 * 2048];
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                const u32 X = p % 5 * (W + 1) + x + 1, Y = y + 1;
                const u32 at = (X & 1) | (Y & 1) << 1 | (X & 2) << 1 | (Y & 2) << 2 | (X & 4) << 2 | (Y & 4) << 3;
                const u8 v = s[(Y / 8 * 16 + X / 8) * 32 + at / 2];
                to[y][x] = at & 1 ? v >> 4 : v & 15;
            }
    }
};

// one size of it, as a DS's font file: four shades
std::vector<u8> sized(const Open &o, int w, int h, int base) {
    const u32 n = (u32)o.letters.size(), cell = (w * h * 2 + 7) / 8;
    const u32 pics = 0x10 + 0x20, wide = pics + ((0x10 + n * cell + 3) & ~3u), map = wide + ((0x10 + n * 3 + 3) & ~3u), size = map + ((0x16 + n * 4 + 3) & ~3u);
    std::vector<u8> v(size, 0);
    auto chunk = [&](u32 at, const char *id, u32 end) { memcpy(&v[at], id, 4), put32(&v[at + 4], end - at); };
    memcpy(&v[0], "RTFN", 4), put16(&v[4], 0xfeff), put16(&v[6], 0x102), put32(&v[8], size), put16(&v[12], 0x10), put16(&v[14], 4);
    chunk(0x10, "FNIF", pics), chunk(pics, "PLGC", wide), chunk(wide, "HDWC", map), chunk(map, "PAMC", size);
    u32 other = 0;
    int widest = 0;
    for (u32 i = 0; i < n; i++) {
        const u32 p = o.letters[i].second;
        if (o.letters[i].first == '?') other = i;
        u8 full[Open::H][Open::W];
        o.picture(p, full);
        // each point, the share of ink in its piece of the large one (in parts of w x h), a little darkened: thin strokes would fade
        u32 bit = 0;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++, bit += 2) {
                u32 ink = 0;
                for (int Y = y * Open::H / h; Y * h < (y + 1) * Open::H; Y++)
                    for (int X = x * Open::W / w; X * w < (x + 1) * Open::W; X++) {
                        const int a = std::min((y + 1) * Open::H, (Y + 1) * h) - std::max(y * Open::H, Y * h);
                        const int b = std::min((x + 1) * Open::W, (X + 1) * w) - std::max(x * Open::W, X * w);
                        ink += full[Y][X] * a * b;
                    }
                const u32 shade = std::min(3u, (ink * 4 + 15 * Open::W * Open::H / 2) / (15 * Open::W * Open::H));
                v[pics + 0x10 + i * cell + bit / 8] |= (u8)(shade << (6 - bit % 8));
            }
        auto less = [&](int a) { return (a * w * 2 + Open::W) / (2 * Open::W); };
        const u8 *from = o.widths[p];
        u8 *to = &v[wide + 0x10 + i * 3];
        to[0] = (u8)std::max(0, less((s8)from[0]));
        to[1] = (u8)std::min(w, (from[1] * w + Open::W - 1) / Open::W);
        to[2] = (u8)std::max(1, less(from[2]));
        widest = std::max(widest, (int)to[2]);
        put16(&v[map + 0x16 + i * 4], o.letters[i].first), put16(&v[map + 0x18 + i * 4], i);
    }
    u8 *const f = &v[0x18], *const g = &v[pics + 8];
    f[1] = (u8)h, put16(f + 2, other), f[5] = f[6] = (u8)w, f[7] = 1;
    put32(f + 8, pics + 8), put32(f + 12, wide + 8), put32(f + 16, map + 8);
    f[0x14] = (u8)h, f[0x15] = (u8)w, f[0x16] = (u8)base;
    g[0] = (u8)w, g[1] = (u8)h, put16(g + 2, cell), g[4] = (u8)base, g[5] = (u8)widest, g[6] = 2;
    put16(&v[wide + 10], n - 1);
    put16(&v[map + 10], 0xffff), v[map + 12] = 2, put16(&v[map + 0x14], n);
    return v;
}

std::vector<u8> made() {
    std::vector<u8> v(k_dsi_font, 0);
    Open o;
    if (!o.load()) return log("[dsi] the open font can't be read\n"), v;
    static const struct { const char *name; int w, h, base; } k_size[3] = {{"open_l.NFTR", 16, 21, 17}, {"open_m.NFTR", 12, 16, 13}, {"open_s.NFTR", 10, 12, 10}};
    memcpy(&v[0], k_mark, 0x80);
    v[0x84] = 3;
    u32 at = 0xa0 + 3 * 0x40;
    for (int i = 0; i < 3; i++) {
        std::vector<u8> one = sized(o, k_size[i].w, k_size[i].h, k_size[i].base);
        // (packed backwards, the console's; here the end just says that nothing of it is)
        one.resize(((one.size() + 15) & ~(size_t)15) + 16, 0);
        put32(&one[one.size() - 8], 8 << 24 | 8);
        const u32 n = (u32)one.size();
        if (at + n > v.size()) return log("[dsi] the open font is larger than its file\n"), v;
        u8 *const e = &v[0xa0 + i * 0x40];
        memcpy(e, k_size[i].name, 12);
        put32(e + 0x20, n), put32(e + 0x24, at), put32(e + 0x28, n);
        Sha1::whole(one.data(), n, e + 0x2c);
        memcpy(&v[at], one.data(), n);
        at += n;
    }
    Sha1::whole(&v[0xa0], 3 * 0x40, &v[0x8c]);
    return v;
}

}  // namespace

const std::vector<u8> &dsi_font() {
    static const std::vector<u8> file = made();  // (when a game first reads it)
    return file;
}

bool dsi_font_sum(const u8 mark[128], u8 sum[20]) {
    if (memcmp(mark, k_mark, 128)) return false;
    Sha1::whole(&dsi_font()[0x80], 0x20, sum);
    return true;
}

}  // namespace ds
