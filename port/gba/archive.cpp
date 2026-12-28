// .zip (stored, deflate) and .7z (copy, LZMA, LZMA2), as much of them as a game's image needs. Nothing in the file is trusted: every size is
// held against what there is, and the image's sum is checked at the end.
#include "archive.h"
#include "names.h"
#include "game.h"

#include <strings.h>

namespace gbx {
namespace {

constexpr u64 k_most = 160u << 20;  // of a solid archive's contents, up to the end of the game's

u32 crc32(const u8 *p, size_t n) {
    static u32 t[256];
    if (!t[1])
        for (u32 i = 0; i < 256; i++) {
            u32 c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? c >> 1 ^ 0xedb88320u : c >> 1;
            t[i] = c;
        }
    u32 c = ~0u;
    while (n--) c = t[(c ^ *p++) & 255] ^ c >> 8;
    return ~c;
}

// ---------------------------------------------------------------- deflate
struct Huffman {
    u16 count[16], symbol[288];
    bool make(const u8 *len, int n) {
        memset(count, 0, sizeof count);
        for (int i = 0; i < n; i++) count[len[i]]++;
        count[0] = 0;
        u16 at[16] = {};
        int left = 1;
        for (int i = 1; i < 16; i++) {
            left = left * 2 - count[i];
            if (left < 0) return false;
            at[i] = (u16)(at[i - 1] + count[i - 1]);
        }
        for (int i = 0; i < n; i++)
            if (len[i]) symbol[at[len[i]]++] = (u16)i;
        return true;
    }
};
bool inflate(const u8 *in, size_t n, u8 *out, size_t size) {
    size_t at = 0, to = 0;
    u64 hold = 0;
    int have = 0;
    bool bad = false;
    auto bits = [&](int k) -> u32 {
        while (have < k) {
            if (at >= n) return bad = true, 0;
            hold |= (u64)in[at++] << have, have += 8;
        }
        const u32 v = (u32)(hold & ((1ull << k) - 1));
        return hold >>= k, have -= k, v;
    };
    auto next = [&](const Huffman &h) -> int {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l < 16; l++) {
            code |= (int)bits(1);
            if (bad) return -1;
            const int c = h.count[l];
            if (code - c < first) return h.symbol[index + (code - first)];
            index += c, first = (first + c) << 1, code <<= 1;
        }
        return -1;
    };
    static const u16 lb[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const u8 lx[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const u16 db[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                               193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    Huffman ll, dd;
    for (bool last = false; !last && !bad;) {
        last = bits(1);
        const u32 kind = bits(2);
        if (kind == 0) {
            hold = 0, have = 0;  // (whole bytes are never held over: bits() takes them one by one)
            if (at + 4 > n) return false;
            const u32 k = ld<u16>(in + at);
            at += 4;
            if (at + k > n || to + k > size) return false;
            memcpy(out + to, in + at, k), at += k, to += k;
            continue;
        }
        u8 len[320] = {};
        if (kind == 1) {
            for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            ll.make(len, 288);
            for (int i = 0; i < 30; i++) len[i] = 5;
            dd.make(len, 30);
        } else if (kind == 2) {
            const int nl = (int)bits(5) + 257, nd = (int)bits(5) + 1, nc = (int)bits(4) + 4;
            static const u8 order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            for (int i = 0; i < nc; i++) len[order[i]] = (u8)bits(3);
            if (bad || nl > 286 || nd > 30 || !ll.make(len, 19)) return false;
            memset(len, 0, sizeof len);
            for (int i = 0; i < nl + nd;) {
                const int s = next(ll);
                if (s < 0) return false;
                if (s < 16) {
                    len[i++] = (u8)s;
                    continue;
                }
                if (s == 16 && !i) return false;
                const u8 v = s == 16 ? len[i - 1] : 0;
                int k = s == 16 ? 3 + (int)bits(2) : s == 17 ? 3 + (int)bits(3) : 11 + (int)bits(7);
                if (i + k > nl + nd) return false;
                while (k--) len[i++] = v;
            }
            if (!dd.make(len + nl, nd) || !ll.make(len, nl)) return false;
        } else {
            return false;
        }
        for (;;) {
            const int s = next(ll);
            if (s < 0) return false;
            if (s < 256) {
                if (to >= size) return false;
                out[to++] = (u8)s;
            } else if (s == 256) {
                break;
            } else {
                if (s > 285) return false;
                size_t k = lb[s - 257] + bits(lx[s - 257]);
                const int d = next(dd);
                if (d < 0 || d > 29) return false;
                const size_t back = db[d] + (size_t)bits(d < 2 ? 0 : d / 2 - 1);
                if (bad || back > to || to + k > size) return false;
                for (; k; k--, to++) out[to] = out[to - back];
            }
        }
    }
    return !bad && to == size;
}

// ---------------------------------------------------------------- LZMA
// Decoded straight into the whole output, which is its own dictionary. `want`: where to stop (a solid archive needn't be read to its end)
struct Lzma {
    const u8 *in, *end;
    u8 *out;
    size_t pos = 0, base = 0;  // `base`: where the dictionary began
    u32 range = 0, code = 0;
    bool bad = false;
    int lc = 0, lp = 0, pb = 0;
    u32 state = 0, rep[4] = {};
    struct Len {
        u16 choice[2], low[16][8], mid[16][8], high[256];
    };
    struct Probs {
        u16 match[12][16], is_rep[12], rep0[12], rep0long[12][16], rep1[12], rep2[12], slot[4][64], spec[128], align[16];
        Len len, rep_len;
        u16 lit[0x300 << 4];
    };
    std::unique_ptr<Probs> p = std::make_unique<Probs>();

    bool props(u8 b) {
        if (b >= 225) return false;
        lc = b % 9, b /= 9, lp = b % 5, pb = b / 5;
        return lc + lp <= 4;
    }
    void fresh() {
        u16 *q = (u16 *)p.get();
        std::fill(q, q + sizeof(Probs) / 2, (u16)1024);
        state = 0, rep[0] = rep[1] = rep[2] = rep[3] = 0;
    }
    u8 byte() {
        if (in < end) return *in++;
        return bad = true, 0;
    }
    void start() {
        if (byte()) bad = true;
        range = ~0u, code = 0;
        for (int i = 0; i < 4; i++) code = code << 8 | byte();
    }
    u32 bit(u16 &q) {
        if (range < 1u << 24) range <<= 8, code = code << 8 | byte();
        const u32 b = (range >> 11) * q;
        if (code < b) return range = b, q = (u16)(q + ((2048 - q) >> 5)), 0;
        return range -= b, code -= b, q = (u16)(q - (q >> 5)), 1;
    }
    u32 tree(u16 *q, int n) {
        u32 m = 1;
        for (int i = 0; i < n; i++) m = m << 1 | bit(q[m]);
        return m - (1u << n);
    }
    u32 back(u16 *q, int n) {  // the lowest bit first
        u32 m = 1, v = 0;
        for (int i = 0; i < n; i++) {
            const u32 b = bit(q[m]);
            m = m << 1 | b, v |= b << i;
        }
        return v;
    }
    u32 length(Len &l, u32 ps) {
        if (!bit(l.choice[0])) return 2 + tree(l.low[ps], 3);
        if (!bit(l.choice[1])) return 10 + tree(l.mid[ps], 3);
        return 18 + tree(l.high, 8);
    }
    // up to `to` in the output: whether it got there. (A length that would go past `most` is an error; past `to` only, it is cut)
    bool run(size_t to, bool cut) {
        while (pos < to && !bad) {
            const u32 at = (u32)(pos - base), ps = at & ((1u << pb) - 1);
            if (!bit(p->match[state][ps])) {
                const u32 before = pos > base ? out[pos - 1] : 0;
                u16 *q = p->lit + 0x300 * (((at & ((1u << lp) - 1)) << lc) + (before >> (8 - lc)));
                u32 m = 1;
                if (state >= 7) {
                    if (rep[0] >= pos - base) return false;
                    u32 seen = out[pos - rep[0] - 1];
                    while (m < 256) {
                        const u32 s = seen >> 7 & 1, b = bit(q[((1 + s) << 8) + m]);
                        seen <<= 1, m = m << 1 | b;
                        if (s != b) break;
                    }
                }
                while (m < 256) m = m << 1 | bit(q[m]);
                out[pos++] = (u8)m;
                state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
                continue;
            }
            u32 n;
            if (bit(p->is_rep[state])) {
                if (!bit(p->rep0[state])) {
                    if (!bit(p->rep0long[state][ps])) {
                        if (rep[0] >= pos - base) return false;
                        out[pos] = out[pos - rep[0] - 1], pos++;
                        state = state < 7 ? 9 : 11;
                        continue;
                    }
                } else {
                    u32 d;
                    if (!bit(p->rep1[state])) d = rep[1];
                    else {
                        if (!bit(p->rep2[state])) d = rep[2];
                        else d = rep[3], rep[3] = rep[2];
                        rep[2] = rep[1];
                    }
                    rep[1] = rep[0], rep[0] = d;
                }
                n = length(p->rep_len, ps);
                state = state < 7 ? 8 : 11;
            } else {
                rep[3] = rep[2], rep[2] = rep[1], rep[1] = rep[0];
                n = length(p->len, ps);
                state = state < 7 ? 7 : 10;
                const u32 slot = tree(p->slot[std::min(n - 2, 3u)], 6);
                u32 d = slot;
                if (slot >= 4) {
                    const int more = (int)(slot >> 1) - 1;
                    d = (2 | (slot & 1)) << more;
                    if (slot < 14) {
                        d += back(p->spec + d - slot, more);
                    } else {
                        u32 v = 0;
                        for (int i = 0; i < more - 4; i++) {
                            if (range < 1u << 24) range <<= 8, code = code << 8 | byte();
                            range >>= 1;
                            const u32 b = code >= range;
                            if (b) code -= range;
                            v = v << 1 | b;
                        }
                        d += (v << 4) + back(p->align, 4);
                        if (d == ~0u) return false;  // (the mark of an end: before what was promised)
                    }
                }
                rep[0] = d;
            }
            if (rep[0] >= pos - base) return false;
            if (n > to - pos) {
                if (!cut) return false;
                n = (u32)(to - pos);
            }
            for (const u8 *from = out + pos - rep[0] - 1; n; n--) out[pos++] = *from++;
        }
        return !bad;
    }
};
bool lzma2(const u8 *in, size_t n, u8 *out, size_t want) {
    Lzma z;
    z.in = in, z.end = in + n, z.out = out;
    bool ready = false, known = false;
    while (z.pos < want) {
        const u8 c = z.byte();
        if (z.bad || c == 0) return false;
        if (c < 0x80) {
            if (c > 2) return false;
            size_t k = z.byte() << 8;
            k = (k | z.byte()) + 1;
            if (c == 1) z.base = z.pos;
            if (z.bad || k > (size_t)(z.end - z.in)) return false;
            memcpy(out + z.pos, z.in, std::min(k, want - z.pos));
            z.in += k, z.pos += std::min(k, want - z.pos);
            continue;
        }
        size_t k = (size_t)(c & 31) << 16;
        k |= (size_t)z.byte() << 8, k = (k | z.byte()) + 1;
        size_t packed = (size_t)z.byte() << 8;
        packed = (packed | z.byte()) + 1;
        const int how = c >> 5 & 3;  // 1: a fresh state; 2: new properties too; 3: and a new dictionary
        if (how == 3) z.base = z.pos;
        if (how >= 2) known = z.props(z.byte());
        if (how) z.fresh(), ready = known;
        if (z.bad || !ready || packed > (size_t)(z.end - z.in)) return false;
        const u8 *const after = z.in + packed;
        z.end = after;
        z.start();
        const bool cut = k > want - z.pos;
        if (!z.run(cut ? want : z.pos + k, cut)) return false;
        z.in = after, z.end = in + n;
    }
    return true;
}

// ---------------------------------------------------------------- 7z
struct Reader {
    const u8 *p, *end;
    bool bad = false;
    u8 byte() {
        if (p < end) return *p++;
        return bad = true, 0;
    }
    u64 num() {
        const u8 first = byte();
        u64 v = 0;
        for (int i = 0; i < 8; i++) {
            const u8 mask = (u8)(0x80 >> i);
            if (!(first & mask)) return v | (u64)(first & (mask - 1)) << (8 * i);
            v |= (u64)byte() << (8 * i);
        }
        return v;
    }
    u32 count(u64 most = 1 << 16) {  // of things that follow
        const u64 v = num();
        if (v > most) return bad = true, 0;
        return (u32)v;
    }
    void skip(u64 n) {
        if (n > (u64)(end - p)) bad = true, p = end;
        else p += n;
    }
    u32 u32le() {
        u32 v = 0;
        for (int i = 0; i < 4; i++) v |= (u32)byte() << (8 * i);
        return v;
    }
    std::vector<bool> flags(u32 n) {
        std::vector<bool> v(n);
        u8 b = 0;
        for (u32 i = 0; i < n; i++) {
            if (!(i & 7)) b = byte();
            v[i] = b >> (7 - (i & 7)) & 1;
        }
        return v;
    }
    std::vector<std::pair<bool, u32>> sums(u32 n) {
        std::vector<bool> has = byte() ? std::vector<bool>(n, true) : flags(n);
        std::vector<std::pair<bool, u32>> v(n);
        for (u32 i = 0; i < n; i++)
            if (has[i]) v[i] = {true, u32le()};
        return v;
    }
};
struct Folder {
    u32 id = 0, packs = 1;  // the method, and how many packed streams are its own
    bool known = true;      // (one coder, one stream)
    std::vector<u8> props;
    u32 outs = 1;
    u64 size = 0;
    std::pair<bool, u32> sum{};
};
struct Part {  // a file's bytes, in a folder's
    u32 folder;
    u64 at, size;
    std::pair<bool, u32> sum;
};
struct Streams {
    u64 at = 0;
    std::vector<u64> packs;
    std::vector<Folder> folders;
    std::vector<Part> parts;
    bool read(Reader &r) {
        u8 t = r.byte();
        if (t == 6) {
            at = r.num();
            const u32 n = r.count();
            for (t = r.byte(); t && !r.bad; t = r.byte()) {
                if (t == 9)
                    for (u32 i = 0; i < n && !r.bad; i++) packs.push_back(r.num());
                else if (t == 10) r.sums(n);
                else return false;
            }
            t = r.byte();
        }
        if (t == 7) {
            if (r.byte() != 11) return false;
            const u32 n = r.count();
            if (r.byte()) return false;  // (kept elsewhere: nobody writes it)
            for (u32 i = 0; i < n && !r.bad; i++) {
                Folder f;
                const u32 coders = r.count(32);
                u32 ins = 0, outs = 0;
                for (u32 c = 0; c < coders && !r.bad; c++) {
                    const u8 how = r.byte();
                    f.id = 0;
                    if ((how & 15) > 4) f.known = false;
                    for (int k = 0; k < (how & 15); k++) f.id = f.id << 8 | r.byte();
                    if (how & 16) ins += r.count(32), outs += r.count(32), f.known = false;
                    else ins++, outs++;
                    if (how & 32)
                        for (u32 k = r.count(); k && !r.bad; k--) f.props.push_back(r.byte());
                }
                if (r.bad || !outs || outs > 64 || ins + 1 < outs) return false;
                if (coders != 1) f.known = false;
                for (u32 k = 0; k + 1 < outs; k++) r.num(), r.num();
                f.packs = ins - (outs - 1), f.outs = outs;
                if (f.packs > 1)
                    for (u32 k = 0; k < f.packs; k++) r.num();
                folders.push_back(f);
            }
            if (r.byte() != 12) return false;
            for (Folder &f : folders)
                for (u32 k = 0; k < f.outs; k++) f.size = r.num();
            for (t = r.byte(); t && !r.bad; t = r.byte()) {
                if (t != 10) return false;
                const auto s = r.sums((u32)folders.size());
                for (size_t i = 0; i < s.size(); i++) folders[i].sum = s[i];
            }
            t = r.byte();
        }
        std::vector<u32> each(folders.size(), 1);
        bool listed = false;
        auto divide = [&](Reader *sizes) {
            listed = true;
            for (u32 i = 0; i < folders.size(); i++) {
                u64 from = 0;
                for (u32 k = 0; k < each[i]; k++) {
                    const u64 left = folders[i].size - from, s = k + 1 == each[i] || !sizes ? left : sizes->num();
                    if (s > left || parts.size() > 1 << 16) return false;
                    parts.push_back({i, from, s, each[i] == 1 ? folders[i].sum : std::pair<bool, u32>{}}), from += s;
                }
            }
            return true;
        };
        if (t == 8) {
            for (t = r.byte(); t && !r.bad; t = r.byte()) {
                if (t == 13) {
                    for (u32 &e : each) e = r.count();
                } else if (t == 9) {
                    if (listed || !divide(&r)) return false;
                } else if (t == 10) {
                    if (!listed && !divide(nullptr)) return false;
                    std::vector<Part *> open;
                    for (Part &p : parts)
                        if (!p.sum.first) open.push_back(&p);
                    const auto s = r.sums((u32)open.size());
                    for (size_t i = 0; i < s.size(); i++) open[i]->sum = s[i];
                } else {
                    return false;
                }
            }
            t = r.byte();
        }
        if (!listed && !divide(nullptr)) return false;
        return t == 0 && !r.bad;
    }
};
struct Source {
    FILE *f = nullptr;
    u64 size = 0;
    explicit Source(const std::string &path) : f(fopen(path.c_str(), "rb")) {
        if (f) fseeko(f, 0, SEEK_END), size = (u64)ftello(f);
    }
    ~Source() {
        if (f) fclose(f);
    }
    bool get(u64 at, u64 n, std::vector<u8> &v) {
        if (!f || at > size || n > size - at || n > k_most) return false;
        v.resize((size_t)n);
        return !fseeko(f, (off_t)at, SEEK_SET) && fread(v.data(), 1, v.size(), f) == v.size();
    }
};
// a folder's first `want` bytes
bool unpack(Source &src, const Streams &s, u32 folder, u64 want, std::vector<u8> &out, std::string *err) {
    const Folder &f = s.folders[folder];
    if (!f.known || (f.id != 0 && f.id != 0x030101 && f.id != 0x21)) return *err = "The archive is packed in a way that isn't known yet.", false;
    if (want > k_most || want > f.size) return *err = "The archive is too large.", false;
    size_t first = 0;
    for (u32 i = 0; i < folder; i++) first += s.folders[i].packs;
    if (first >= s.packs.size()) return false;
    u64 at = 32 + s.at;
    for (size_t i = 0; i < first; i++) at += s.packs[i];
    std::vector<u8> in;
    if (!src.get(at, s.packs[first], in)) return false;
    if (f.id == 0) {
        if (in.size() < want) return false;
        in.resize((size_t)want), out.swap(in);
        return true;
    }
    out.assign((size_t)want, 0);
    if (f.id == 0x21) return lzma2(in.data(), in.size(), out.data(), out.size());
    Lzma z;
    if (f.props.size() < 5 || !z.props(f.props[0])) return false;
    z.in = in.data(), z.end = in.data() + in.size(), z.out = out.data();
    z.fresh(), z.start();
    return z.run(out.size(), want < f.size);
}

struct Found {
    std::string name;
    bool zip = false;
    // zip
    u64 at = 0, packed = 0, size = 0;
    u32 method = 0, sum = 0;
    // 7z
    Streams s;
    Part part{};
};
bool look7(Source &src, Found &o, std::string *err) {
    std::vector<u8> h;
    if (!src.get(0, 32, h)) return false;
    if (!src.get(32 + ld<u64>(h.data() + 12), ld<u64>(h.data() + 20), h)) return false;
    for (int turn = 0; turn < 4; turn++) {
        Reader r{h.data(), h.data() + h.size()};
        u8 t = r.byte();
        if (t == 0x17) {  // the list is packed itself
            Streams s;
            if (!s.read(r) || s.folders.empty()) return false;
            std::vector<u8> v;
            if (!unpack(src, s, 0, s.folders[0].size, v, err)) return false;
            if (s.folders[0].sum.first && crc32(v.data(), v.size()) != s.folders[0].sum.second) return false;
            h.swap(v);
            continue;
        }
        if (t != 1) return false;
        t = r.byte();
        if (t == 2) {
            while (r.byte() && !r.bad) r.skip(r.num());
            t = r.byte();
        }
        if (t == 3) return false;
        if (t == 4) {
            if (!o.s.read(r)) return false;
            t = r.byte();
        }
        if (t != 5) return false;
        const u32 n = r.count();
        std::vector<bool> empty(n);
        std::vector<std::string> names(n);
        while (!r.bad) {
            const u64 kind = r.num();
            if (!kind) break;
            const u64 size = r.num();
            if (size > (u64)(r.end - r.p)) return false;
            Reader q{r.p, r.p + size};
            r.skip(size);
            if (kind == 14) empty = q.flags(n);
            if (kind == 17 && !q.byte())
                for (std::string &s : names)
                    while (!q.bad) {
                        u32 c = q.byte();
                        c |= (u32)q.byte() << 8;
                        if (!c) break;
                        s += c < 128 ? (char)c : '_';
                    }
        }
        size_t k = 0;
        for (u32 i = 0; i < n; i++) {
            if (empty[i]) continue;
            if (k >= o.s.parts.size()) return false;
            if (Game::is_rom(names[i])) return o.name = names[i], o.part = o.s.parts[k], true;
            k++;
        }
        return true;
    }
    return false;
}
bool lookzip(Source &src, Found &o) {
    std::vector<u8> v;
    const u64 tail = std::min<u64>(src.size, 0x10000 + 22);
    if (tail < 22 || !src.get(src.size - tail, tail, v)) return false;
    size_t e = v.size() - 22;
    while (ld<u32>(v.data() + e) != 0x06054b50)
        if (!e--) return false;
    const u32 n = ld<u16>(v.data() + e + 10);
    std::vector<u8> list;
    if (!src.get(ld<u32>(v.data() + e + 16), ld<u32>(v.data() + e + 12), list)) return false;
    size_t p = 0;
    for (u32 i = 0; i < n; i++) {
        if (p + 46 > list.size() || ld<u32>(&list[p]) != 0x02014b50) return false;
        const size_t nl = ld<u16>(&list[p + 28]), more = nl + ld<u16>(&list[p + 30]) + ld<u16>(&list[p + 32]);
        if (p + 46 + more > list.size()) return false;
        const std::string name((const char *)&list[p] + 46, nl);
        if (Game::is_rom(name)) {
            if (list[p + 8] & 1) return false;  // (with a password)
            o.zip = true, o.name = name, o.method = ld<u16>(&list[p + 10]), o.sum = ld<u32>(&list[p + 16]);
            o.packed = ld<u32>(&list[p + 20]), o.size = ld<u32>(&list[p + 24]);
            if (!src.get(ld<u32>(&list[p + 42]), 30, v) || ld<u32>(v.data()) != 0x04034b50) return false;
            o.at = (u64)ld<u32>(&list[p + 42]) + 30 + ld<u16>(v.data() + 26) + ld<u16>(v.data() + 28);
            return true;
        }
        p += 46 + more;
    }
    return true;
}
bool look(Source &src, Found &o, std::string *err) {
    std::vector<u8> v;
    if (!src.f || !src.get(0, 6, v)) return *err = "The file can't be read.", false;
    *err = "The archive can't be read.";
    if (!(memcmp(v.data(), "7z\xbc\xaf\x27\x1c", 6) ? lookzip(src, o) : look7(src, o, err))) return false;
    if (o.name.empty()) return *err = "There is no game in the archive.", false;
    return true;
}

}  // namespace

bool is_archive(const std::string &f) { return archive_file(f); }
std::string archive_name(const std::string &path, u32 *sum) {
    Source src(path);
    Found o;
    std::string err;
    const bool there = look(src, o, &err);
    if (sum) *sum = !there ? 0 : o.zip ? o.sum : o.part.sum.first ? o.part.sum.second : 0;
    return there ? o.name : "";
}
bool archive_read(const std::string &path, std::vector<u8> &out, std::string *err) {
    Source src(path);
    Found o;
    if (!look(src, o, err)) return false;
    *err = "The archive is damaged.";
    const u64 size = o.zip ? o.size : o.part.size;
    if (size > 32u << 20) return *err = "This isn't a game's image.", false;
    std::pair<bool, u32> sum{true, o.sum};
    if (o.zip) {
        std::vector<u8> in;
        if (!src.get(o.at, o.packed, in)) return false;
        if (o.method == 0 && in.size() == size) out.swap(in);
        else if (o.method != 8) return *err = "The archive is packed in a way that isn't known yet.", false;
        else if (out.assign((size_t)size, 0); !inflate(in.data(), in.size(), out.data(), out.size())) return out.clear(), false;
    } else {
        if (o.part.at + size > k_most) return *err = "The archive is too large.", false;
        if (!unpack(src, o.s, o.part.folder, o.part.at + size, out, err)) return out.clear(), false;
        out.erase(out.begin(), out.begin() + (ptrdiff_t)o.part.at);
        sum = o.part.sum;
    }
    if (sum.first && crc32(out.data(), out.size()) != sum.second) return out.clear(), false;
    return true;
}

}  // namespace gbx
