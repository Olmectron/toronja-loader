// Texture packs in the layout Citra, Azahar and Toronja load: <dir>/<TITLE ID, 16 hex digits>/ with PNG files anywhere under it named
//   tex1_<width>x<height>_<HASH, 16 hex digits>_<format>[_mip<level>].png
// and an optional pack.json there: {"options": {"use_new_hash": bool, "skip_mipmap": bool, "flip_png_files": bool},
// "textures": {"<HASH>": "file.png" | ["a.png", ...]}} (the last gives a file, by its name, more hashes than the one in its name).
//
// The hash is CityHash64 of one level of the texture (texhash.h): the new scheme (pack.json with use_new_hash true, the default there)
// hashes the guest bytes as they are, the old one (no pack.json, or use_new_hash false) the level as Citra's decoder lays it out.
// No pack.json also means skip_mipmap: only level 0 is replaced and the others are made from it, as when a level has no picture.
//
// RECOMP_TEXTURE_DIRS (';'-separated folders holding <TITLE ID>/) turns it on: the port sets it (port/switch/frontend_switch.cpp);
// RECOMP_TEXTURE_ROOTS: folders that are a pack of this game themselves, whatever their names. Without either, or without the game's folder in them, nothing here costs anything after one look at the first texture list.
// The folder is walked and the pictures decoded on a thread of their own: a texture shows as the game's own until its picture is ready.
// RECOMP_TEXTURE_MB: the decoded pictures kept in memory (default 256 MB), the least recently used dropped over it.
#include "gpu/texpack.h"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cctype>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

#include "../loader.h"
#include "gpu/pica.h"
#include "gpu/texhash.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include "ext/stb_image.h"

// The port may put the pack's thread where it costs the game least (Switch: the lowest priority); a weak default does nothing
__attribute__((weak)) void texpack_thread_started() {}

namespace gpu {

bool g_texpack = false;
u32 g_texpack_gen = 0;

namespace {

// ---------------------------------------------------------------- the pack, as found (written by the pack's thread before `ready`)
struct Pack {
    std::string dir;
    bool use_new_hash = true, skip_mipmap = false, flip = true;
    std::vector<std::string> files;          // the pictures' paths
    std::unordered_map<u64, u32> by_hash;    // hash -> files index
} pack;
std::atomic<bool> ready{false};

// the GPU thread's
std::unordered_map<u64, std::unique_ptr<TexRepl>> repls;
u64 tick_count = 1;
u64 budget = 256ull << 20;
std::atomic<u64> resident_bytes{0};
u32 found_logged = 0;

// the queue of pictures to decode
std::mutex q_mu;
std::condition_variable q_cv;
std::deque<TexRepl *> queue;
const size_t QUEUE_MAX = 64;

// ---------------------------------------------------------------- pack.json: a small JSON reader (comments allowed, as Citra's)
struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    std::string s;
    std::vector<Json> items;                           // array items, or object values
    std::vector<std::string> keys;                     // object keys
    const Json *get(const char *k) const {
        for (size_t i = 0; i < keys.size(); i++)
            if (keys[i] == k) return &items[i];
        return nullptr;
    }
};

struct JsonReader {
    const char *p, *end;
    bool ok = true;
    void ws() {
        while (p < end) {
            if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
            else if (p + 1 < end && p[0] == '/' && p[1] == '/') {
                while (p < end && *p != '\n') p++;
            } else if (p + 1 < end && p[0] == '/' && p[1] == '*') {
                p += 2;
                while (p + 1 < end && !(p[0] == '*' && p[1] == '/')) p++;
                p = std::min(p + 2, end);
            } else break;
        }
    }
    bool str(std::string &out) {
        if (p >= end || *p != '"') return ok = false;
        p++;
        while (p < end && *p != '"') {
            char c = *p++;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (p >= end) return ok = false;
            c = *p++;
            switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                if (end - p < 4) return ok = false;
                u32 cp = (u32)strtoul(std::string(p, 4).c_str(), nullptr, 16);
                p += 4;
                if (cp < 0x80) out += (char)cp;
                else if (cp < 0x800) out += (char)(0xC0 | (cp >> 6)), out += (char)(0x80 | (cp & 0x3F));
                else out += (char)(0xE0 | (cp >> 12)), out += (char)(0x80 | ((cp >> 6) & 0x3F)), out += (char)(0x80 | (cp & 0x3F));
                break;
            }
            default: out += c;  // \" \\ \/
            }
        }
        if (p >= end) return ok = false;
        p++;
        return true;
    }
    bool value(Json &v, int depth = 0) {
        if (depth > 32) return ok = false;
        ws();
        if (p >= end) return ok = false;
        if (*p == '{') {
            v.type = Json::Obj;
            p++;
            ws();
            if (p < end && *p == '}') return p++, true;
            for (;;) {
                ws();
                std::string k;
                if (!str(k)) return false;
                ws();
                if (p >= end || *p != ':') return ok = false;
                p++;
                v.keys.push_back(std::move(k));
                v.items.emplace_back();
                if (!value(v.items.back(), depth + 1)) return false;
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}') return p++, true;
                return ok = false;
            }
        }
        if (*p == '[') {
            v.type = Json::Arr;
            p++;
            ws();
            if (p < end && *p == ']') return p++, true;
            for (;;) {
                v.items.emplace_back();
                if (!value(v.items.back(), depth + 1)) return false;
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']') return p++, true;
                return ok = false;
            }
        }
        if (*p == '"') {
            v.type = Json::Str;
            return str(v.s);
        }
        auto word = [&](const char *w) {
            const size_t n = strlen(w);
            if ((size_t)(end - p) >= n && !memcmp(p, w, n)) return p += n, true;
            return false;
        };
        if (word("true")) return v.type = Json::Bool, v.b = true, true;
        if (word("false")) return v.type = Json::Bool, v.b = false, true;
        if (word("null")) return v.type = Json::Null, true;
        const char *s = p;
        while (p < end && (isdigit((unsigned char)*p) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E')) p++;
        if (p == s) return ok = false;
        v.type = Json::Num;
        v.s.assign(s, p);
        return true;
    }
};

bool read_file(const std::string &path, std::vector<u8> &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    u8 buf[65536];
    for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) out.insert(out.end(), buf, buf + n);
    fclose(f);
    return true;
}

bool is_dir(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string base_name(const std::string &p) {
    const size_t s = p.find_last_of("/\\");
    return s == std::string::npos ? p : p.substr(s + 1);
}

std::string lower(std::string s) {
    for (char &c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// pack.json: the options, and file name -> the hashes it also stands for. False if there's none (or it can't be read).
bool read_config(const std::string &dir, std::unordered_map<std::string, std::vector<u64>> &names) {
    std::vector<u8> text;
    if (!read_file(dir + "/pack.json", text)) return false;
    JsonReader r{(const char *)text.data(), (const char *)text.data() + text.size()};
    Json root;
    if (!r.value(root) || root.type != Json::Obj) {
        LOG("[tex] %s/pack.json can't be read as JSON: its options are taken as the defaults (new hash)\n", dir.c_str());
        return true;  // (Citra reads it as there: the defaults of a pack that has one)
    }
    if (const Json *o = root.get("options")) {
        auto flag = [&](const char *k, bool &v) {
            if (const Json *j = o->get(k); j && j->type == Json::Bool) v = j->b;
        };
        flag("skip_mipmap", pack.skip_mipmap);
        flag("flip_png_files", pack.flip);
        flag("use_new_hash", pack.use_new_hash);
    }
    if (const Json *t = root.get("textures"); t && t->type == Json::Obj) {
        for (size_t i = 0; i < t->keys.size(); i++) {
            char *e = nullptr;
            const u64 h = strtoull(t->keys[i].c_str(), &e, 16);
            if (e == t->keys[i].c_str()) continue;
            const Json &v = t->items[i];
            if (v.type == Json::Str) names[base_name(v.s)].push_back(h);
            else if (v.type == Json::Arr)
                for (const Json &f : v.items)
                    if (f.type == Json::Str) names[base_name(f.s)].push_back(h);
        }
    }
    return true;
}

// every file under dir, as Citra's walk (64 levels deep)
void walk(const std::string &dir, int depth, std::vector<std::string> &out) {
    if (depth > 64) return;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (dirent *de = readdir(d)) {
        const std::string n = de->d_name;
        if (n == "." || n == "..") continue;
        const std::string p = dir + "/" + n;
        bool sub;
#ifdef DT_DIR
        if (de->d_type == DT_DIR) sub = true;
        else if (de->d_type == DT_REG) sub = false;
        else
#endif
            sub = is_dir(p);
        if (sub) walk(p, depth + 1, out);
        else out.push_back(p);
    }
    closedir(d);
}

u32 unsupported = 0, normal_maps = 0;

void make_index(const std::string &dir, bool has_config, std::unordered_map<std::string, std::vector<u64>> &names) {
    if (!has_config) pack.use_new_hash = false, pack.skip_mipmap = true;  // (Citra's "legacy defaults")
    std::vector<std::string> all;
    walk(dir, 0, all);
    std::sort(all.begin(), all.end());  // (which of two pictures for one hash wins: the same each time)
    for (const std::string &path : all) {
        const std::string name = base_name(path);
        std::vector<std::string> parts;
        for (size_t s = 0;;) {
            const size_t d = name.find('.', s);
            parts.push_back(name.substr(s, d == std::string::npos ? std::string::npos : d - s));
            if (d == std::string::npos) break;
            s = d + 1;
        }
        if (parts.size() < 2 || parts.size() > 3) continue;
        const std::string ext = lower(parts.back());
        if (ext == "dds" || ext == "ktx") {
            unsupported++;
            continue;
        }
        if (ext != "png") continue;
        if (parts.size() == 3) {
            if (parts[1] == "norm") normal_maps++;  // (a material's normal map: not drawn here)
            if (parts[1] == "norm") continue;
        }
        std::vector<u64> hashes;
        if (auto it = names.find(name); it != names.end()) hashes = it->second;
        unsigned w, h, f;
        unsigned long long hv = 0;
        if (sscanf(parts[0].c_str(), "tex1_%ux%u_%llX_%u", &w, &h, &hv, &f) == 4 && std::find(hashes.begin(), hashes.end(), (u64)hv) == hashes.end())
            hashes.push_back(hv);
        if (hashes.empty()) continue;
        const u32 idx = (u32)pack.files.size();
        pack.files.push_back(path);
        for (u64 x : hashes) pack.by_hash.emplace(x, idx);  // (the first picture for a hash stays, as in Citra)
    }
}

// ---------------------------------------------------------------- decoding
void downsample(const TexReplLevel &a, TexReplLevel &b);

// The longest side a picture is kept at (RECOMP_TEXTURE_MAX_SIDE, default 4096): bigger ones are halved as they load. A pack for game Z3's
// Mask 3D scales the 1024x1024 font to 8192x8192, 256 MB as RGBA8: the whole budget, more than the Switch's GL makes a texture of, and
// the text came out as garbage (2026-12-07). 4096 still gives the font 4x its size.
u32 max_side() {
    static u32 m = 0;
    if (!m) {
        const char *e = getenv("RECOMP_TEXTURE_MAX_SIDE");
        m = e && atoi(e) >= 256 ? (u32)atoi(e) : 4096;
    }
    return m;
}

bool decode_png(const std::string &path, TexReplLevel &out) {
    std::vector<u8> file;
    if (!read_file(path, file) || file.empty()) return false;
    int w, h, n;
    if (!stbi_info_from_memory(file.data(), (int)file.size(), &w, &h, &n) || w <= 0 || h <= 0 || w > 8192 || h > 8192) return false;
    u8 *px = stbi_load_from_memory(file.data(), (int)file.size(), &w, &h, &n, 4);
    if (!px) return false;
    out.w = (u32)w, out.h = (u32)h;
    out.data.resize((size_t)w * h);
    for (u32 y = 0; y < out.h; y++) {
        // row 0 is the bottom one here: the PNG's last row when the pack's pictures are stored top row first (flip_png_files)
        const u8 *src = px + (size_t)(pack.flip ? out.h - 1 - y : y) * w * 4;
        u32 *dst = out.data.data() + (size_t)y * w;
        for (u32 x = 0; x < out.w; x++, src += 4) dst[x] = rgba(src[0], src[1], src[2], src[3]);
    }
    stbi_image_free(px);
    if (out.w > max_side() || out.h > max_side()) {
        static u32 told;
        if (told++ < 16) LOG("[tex] %s is %ux%u: halved until its sides are at most %u\n", path.c_str(), out.w, out.h, max_side());
        while (out.w > max_side() || out.h > max_side()) {
            TexReplLevel half;
            downsample(out, half);
            out = std::move(half);
        }
    }
    return true;
}

// the next level from this one: a 2x2 box (a 1-wide side keeps its size)
void downsample(const TexReplLevel &a, TexReplLevel &b) {
    b.w = std::max(1u, a.w / 2), b.h = std::max(1u, a.h / 2);
    b.data.resize((size_t)b.w * b.h);
    for (u32 y = 0; y < b.h; y++)
        for (u32 x = 0; x < b.w; x++) {
            const u32 x0 = std::min(2 * x, a.w - 1), x1 = std::min(2 * x + 1, a.w - 1);
            const u32 y0 = std::min(2 * y, a.h - 1), y1 = std::min(2 * y + 1, a.h - 1);
            const u32 c[4] = {a.data[(size_t)y0 * a.w + x0], a.data[(size_t)y0 * a.w + x1], a.data[(size_t)y1 * a.w + x0],
                              a.data[(size_t)y1 * a.w + x1]};
            u32 o = 0;
            for (u32 sh = 0; sh < 32; sh += 8)
                o |= ((((c[0] >> sh) & 255) + ((c[1] >> sh) & 255) + ((c[2] >> sh) & 255) + ((c[3] >> sh) & 255) + 2) / 4) << sh;
            b.data[(size_t)y * b.w + x] = o;
        }
}

void decode(TexRepl &r) {
    std::vector<TexReplLevel> lv(1);
    if (!decode_png(pack.files[r.file], lv[0])) {
        static u32 told;
        if (told++ < 16) LOG("[tex] can't decode %s\n", pack.files[r.file].c_str());
        r.state.store(TexRepl::Failed, std::memory_order_release);
        return;
    }
    for (u32 l = 1; l < r.levels && (lv.back().w > 1 || lv.back().h > 1); l++) {
        TexReplLevel next;
        const s32 f = l - 1 < r.mip_files.size() ? r.mip_files[l - 1] : -1;
        const u32 ew = std::max(1u, lv[0].w >> l), eh = std::max(1u, lv[0].h >> l);
        if (f < 0 || !decode_png(pack.files[f], next) || next.w != ew || next.h != eh) downsample(lv.back(), next);
        lv.push_back(std::move(next));
    }
    u64 bytes = 0;
    for (auto &l : lv) bytes += l.data.size() * 4;
    r.lv = std::move(lv);
    r.bytes = bytes;
    resident_bytes += bytes;
    r.state.store(TexRepl::Ready, std::memory_order_release);
}

bool stopping;  // (q_mu)
void thread_main(std::vector<std::string> dirs) {
    texpack_thread_started();
    const u64 t0 = now_ms();
    for (const std::string &d : dirs) {
        std::unordered_map<std::string, std::vector<u64>> names;
        const bool cfg = read_config(d, names);
        make_index(d, cfg, names);
        pack.dir = d;
        LOG("[tex] pack: %zu replacements (%zu pictures) in %s, %s hash%s%s, %.0f ms to index\n", pack.by_hash.size(), pack.files.size(), d.c_str(),
            pack.use_new_hash ? "new" : "old", pack.skip_mipmap ? ", levels 1+ made from level 0" : "", cfg ? "" : " (no pack.json)",
            now_ms() - t0);
        if (unsupported || normal_maps)
            LOG("[tex] pack: %u DDS/KTX pictures and %u normal maps left out (PNG colour pictures only)\n", unsupported, normal_maps);
        break;  // (the first folder there is for the game)
    }
    ready.store(true, std::memory_order_release);
    for (;;) {
        TexRepl *r;
        {
            std::unique_lock<std::mutex> lk(q_mu);
            q_cv.wait(lk, [] { return !queue.empty() && !stopping; });
            r = queue.front();
            queue.pop_front();
        }
        decode(*r);
    }
}

void enqueue(TexRepl *r) {
    {
        std::lock_guard<std::mutex> lk(q_mu);
        if (stopping || queue.size() >= QUEUE_MAX) return;  // (asked again at its next draw)
        r->state.store(TexRepl::Queued, std::memory_order_relaxed);
        queue.push_back(r);
    }
    q_cv.notify_one();
}

// over the budget: the pictures no draw has wanted for longest go (not this list's)
void evict() {
    while (resident_bytes.load() > budget) {
        TexRepl *lru = nullptr;
        for (auto &kv : repls) {
            TexRepl *r = kv.second.get();
            if (r->state.load(std::memory_order_acquire) == TexRepl::Ready && r->last_use + 1 < tick_count && (!lru || r->last_use < lru->last_use)) lru = r;
        }
        if (!lru) return;
        resident_bytes -= lru->bytes;
        lru->lv.clear();
        lru->lv.shrink_to_fit();
        lru->bytes = 0;
        lru->state.store(TexRepl::Unloaded, std::memory_order_relaxed);
    }
}

}  // namespace

void texpack_stop() {
    std::lock_guard<std::mutex> lk(q_mu);
    stopping = true;
}

u64 texpack_level_hash(const u8 *src, u32 w, u32 h, u32 fmt, bool new_hash) {
    static std::vector<u8> scratch;  // (the GPU thread's)
    return texhash::level_hash(src, w, h, fmt, new_hash, scratch);
}

bool texpack_tick() {
    static bool started;
    if (!started) {
        started = true;
        const char *env = getenv("RECOMP_TEXTURE_DIRS"), *own = getenv("RECOMP_TEXTURE_ROOTS");
        if (!env) env = "";
        if (!own) own = "";
        if (!*env && !*own) return false;
        if (const char *mb = getenv("RECOMP_TEXTURE_MB"); mb && atoi(mb) > 0) budget = (u64)atoi(mb) << 20;
        char tid[17];
        snprintf(tid, sizeof tid, "%016llX", (unsigned long long)g_game.program_id);
        std::vector<std::string> dirs;
        const std::string list = env;
        for (size_t s = 0; s <= list.size();) {
            size_t e = list.find(';', s);
            if (e == std::string::npos) e = list.size();
            const std::string root = list.substr(s, e - s);
            s = e + 1;
            if (root.empty()) continue;
            if (is_dir(root + "/" + tid)) dirs.push_back(root + "/" + tid);
            else if (is_dir(root + "/" + lower(tid))) dirs.push_back(root + "/" + lower(tid));
        }
        const std::string packs = own;
        for (size_t s = 0; s < packs.size();) {
            const size_t e = std::min(packs.find(';', s), packs.size());
            if (e > s && is_dir(packs.substr(s, e - s))) dirs.push_back(packs.substr(s, e - s));
            s = e + 1;
        }
        if (dirs.empty()) return false;
        g_texpack = true;
        std::thread(thread_main, dirs).detach();
        return false;
    }
    if (!g_texpack) return false;
    tick_count++;
    if (!g_texpack_gen && ready.load(std::memory_order_acquire)) {
        g_texpack_gen = 1;
        if (pack.by_hash.empty()) g_texpack = false;  // (nothing to look for)
        return true;
    }
    if (resident_bytes.load(std::memory_order_relaxed) > budget) evict();
    return false;
}

void texpack_find(TexEntry &e, const u8 *p) {
    e.repl_gen = g_texpack_gen;
    e.repl = nullptr;
    if (!g_texpack_gen || !g_texpack || e.fmt > 13 || e.w < 8 || e.h < 8) return;
    const u64 h0 = texpack_level_hash(p, e.w, e.h, e.fmt, pack.use_new_hash);
    const auto it = pack.by_hash.find(h0);
    if (it == pack.by_hash.end()) return;
    std::unique_ptr<TexRepl> &r = repls[h0];
    if (!r) {
        r = std::make_unique<TexRepl>();
        r->hash = h0;
        r->file = it->second;
        r->levels = std::max(1u, e.levels);
        u32 off = texture_level_bytes(e.w, e.h, e.fmt);
        for (u32 l = 1; l < r->levels; l++) {
            const u32 w = e.w >> l, h = e.h >> l;
            s32 f = -1;
            if (!pack.skip_mipmap && w >= 8 && h >= 8) {
                const auto m = pack.by_hash.find(texpack_level_hash(p + off, w, h, e.fmt, pack.use_new_hash));
                if (m != pack.by_hash.end()) f = (s32)m->second;
            }
            r->mip_files.push_back(f);
            off += texture_level_bytes(w, h, e.fmt);
        }
        if (found_logged < 32) {
            found_logged++;
            LOG("[tex] %08x %ux%u format %u, hash %016llX: %s\n", e.addr, e.w, e.h, e.fmt, (unsigned long long)h0, pack.files[r->file].c_str());
        }
    }
    e.repl = r.get();
}

const TexRepl *texpack_acquire(TexRepl *r) {
    if (!r) return nullptr;
    switch (r->state.load(std::memory_order_acquire)) {
    case TexRepl::Ready: r->last_use = tick_count; return r;
    case TexRepl::Unloaded: enqueue(r); return nullptr;
    default: return nullptr;
    }
}

}  // namespace gpu
