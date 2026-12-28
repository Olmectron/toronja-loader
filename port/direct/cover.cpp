#include "cover.h"

#include <zlib.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace direct {
namespace {

constexpr const char *k_collection = "raw.githubusercontent.com", *k_gametdb = "art.gametdb.com";
constexpr const char *k_console[] = {"Nintendo - Game Boy", "Nintendo - Game Boy Color", "Nintendo - Game Boy Advance"};

// a title alone: no brackets, no number before it ("15. "), and only its letters and digits
std::string plain(const std::string &name) {
    size_t from = 0, to = std::min({name.find(" ("), name.find(" ["), name.size()});
    while (from < to && isdigit((unsigned char)name[from])) from++;
    if (!from || name.compare(from, 2, ". ")) from = 0;
    std::string s;
    for (size_t i = from; i < to; i++)
        if ((unsigned char)name[i] >= 0x80) s += name[i];
        else if (isalnum((unsigned char)name[i])) s += (char)tolower((unsigned char)name[i]);
    return s;
}
int region(const std::string &n) {  // of the same title, which box first
    int k = n.find("(USA") != n.npos ? 0 : n.find("(World") != n.npos ? 1 : n.find("Europe") != n.npos ? 2 : 3;
    for (const char *odd : {"(Beta", "(Proto", "(Demo", "(Sample", "(Kiosk", "(Pirate", "(Unl", "Virtual Console"})
        if (n.find(odd) != n.npos) k += 4;
    return k;
}
std::string quoted(const std::string &line) {
    const size_t a = line.find('"'), b = line.rfind('"');
    return a < b && b != line.npos ? line.substr(a + 1, b - a - 1) : "";
}
std::string in_url(const std::string &s) {
    std::string r;
    for (const unsigned char c : s) {
        char b[4];
        if (isalnum(c) || strchr("-_.~/", c)) r += (char)c;
        else snprintf(b, sizeof b, "%%%02X", c), r += b;
    }
    return r;
}
std::string picture_path(int console, const char *kind, const std::string &file) {
    std::string repo = k_console[console];
    std::replace(repo.begin(), repo.end(), ' ', '_');
    return "/libretro-thumbnails/" + repo + "/master/" + kind + "/" + in_url(file);
}
bool picture(const std::string &f) { return !f.rfind("\x89PNG", 0) || !f.rfind("\xff\xd8\xff", 0); }

// what is asked for, one after the other, until there are enough or nothing answers
struct Search {
    const Get &get;
    const std::function<bool()> &go_on;
    const std::function<void(Cover &&)> &found;
    std::string &why;
    std::vector<std::string> had = {};
    bool lost = false;  // the net is gone, or the player is
    int status(const char *host, const std::string &path, std::string &body) {
        body.clear();
        if (lost || !go_on()) return lost = true, 0;
        const int s = get(host, path, body, why);
        lost = !s;
        return s;
    }
    bool take(const std::string &what, std::string &file) {
        if (std::find(had.begin(), had.end(), file) != had.end()) return false;
        had.push_back(file);
        return found({what, std::move(file)}), true;
    }
};

void gametdb(const CoverOf &g, Search &s) {
    static constexpr struct { char region; const char *folders; } k_regions[] = {{'E', "US"}, {'J', "JA"}, {'K', "KO"}, {'W', "ZH"}, {'C', "ZH"}, {'R', "RU,EN"}, {'D', "DE,EN"},
        {'F', "FR,EN"}, {'S', "ES,EN"}, {'I', "IT,EN"}, {'H', "NL,EN"}, {'U', "AU,EN"}, {'A', "US,EN,JA"}};
    static constexpr struct { const char *folder, *name; } k_languages[] = {{"US", "American"}, {"EN", "English"}, {"FR", "French"}, {"DE", "German"}, {"ES", "Spanish"},
        {"IT", "Italian"}, {"NL", "Dutch"}, {"PT", "Portuguese"}, {"RU", "Russian"}, {"AU", "Australian"}, {"JA", "Japanese"}, {"KO", "Korean"}, {"ZH", "Chinese"}, {"other", "other"}};
    if (g.code.size() != 4) return;
    std::string folders = "EN,FR,DE,ES,IT,NL,PT,RU,AU";  // (Europe's: P, X, Y, Z...)
    for (const auto &r : k_regions)
        if (r.region == g.code[3]) folders = r.folders;
    folders += ",other";
    const std::string base = g.console == CoverOf::DS ? "/ds/" : "/3ds/";
    std::string file;
    bool first = true;
    for (size_t at = 0; at < folders.size() && !s.lost;) {
        const size_t e = std::min(folders.find(',', at), folders.size());
        const std::string folder = folders.substr(at, e - at), end = "/" + folder + "/" + g.code;
        at = e + 1;
        std::string language = folder;
        for (const auto &l : k_languages)
            if (folder == l.folder) language = l.name;
        if (s.status(k_gametdb, base + "coverM" + end + ".jpg", file) != 200 || !picture(file) || !s.take("Its cover (" + language + ")", file) || !first) continue;
        first = false;
        if (s.status(k_gametdb, base + "box" + end + ".png", file) == 200 && picture(file)) s.take("Its box (" + language + ")", file);
        if (s.status(k_gametdb, base + "cart" + end + ".png", file) == 200 && picture(file)) s.take("Its cartridge (" + language + ")", file);
    }
}

// (a Color's game can be in the list of the Game Boy's, and the other way round)
std::vector<int> consoles_of(const CoverOf &g) { return g.console == CoverOf::GBA ? std::vector<int>{2} : std::vector<int>{g.console, 1 - g.console}; }
std::string list_path(int console) { return "/libretro/libretro-database/master/metadat/no-intro/" + in_url(k_console[console]) + ".dat"; }
std::string file_name_of(std::string n) {
    for (char &c : n)
        if (strchr("&*/:`<>?\\|\"", c)) c = '_';
    return n + ".png";
}
bool link(const std::string &file) {  // (a picture can be no more than another's name)
    return file.size() >= 5 && file.size() <= 300 && !file.compare(file.size() - 4, 4, ".png") && file.find('/') == file.npos;
}

void collection(const CoverOf &g, Search &s) {
    for (const int console : consoles_of(g)) {
        std::string list, file;
        if (s.status(k_collection, list_path(console), list) != 200) return;
        std::vector<std::string> names = cover_names(list, g, s.go_on);
        list = std::string();
        if (names.size() > 8) names.resize(8);
        int covers = 0;
        bool title = false;
        for (const std::string &n : names) {
            const size_t bracket = n.find(" (");
            const std::string which = bracket == n.npos ? "" : " " + n.substr(bracket + 1, n.find(')', bracket) - bracket);
            for (const bool box : {true, false}) {
                if (box ? covers >= 4 : title) continue;
                std::string name = file_name_of(n);
                for (int links = 0; links < 2; links++) {
                    if (s.status(k_collection, picture_path(console, box ? "Named_Boxarts" : "Named_Titles", name), file) != 200) break;
                    if (picture(file)) {
                        if (s.take((box ? "Its cover" : "Its title screen") + which, file)) box ? (void)covers++ : (void)(title = true);
                        break;
                    }
                    if (!link(file)) break;
                    name = file;
                }
            }
            if (s.lost) return;
        }
        if (covers || title) return;
    }
}
bool gunzip(const std::string &in, std::string &out) {
    z_stream s{};
    if (inflateInit2(&s, 16 + 15) != Z_OK) return false;
    s.next_in = (Bytef *)in.data(), s.avail_in = (uInt)in.size();
    int r = Z_OK;
    for (std::vector<char> b(1 << 16); r == Z_OK && out.size() < 32u << 20;) {
        s.next_out = (Bytef *)b.data(), s.avail_out = (uInt)b.size();
        r = inflate(&s, Z_NO_FLUSH);
        out.append(b.data(), b.size() - s.avail_out);
    }
    inflateEnd(&s);
    return r == Z_STREAM_END;
}

}  // namespace

std::vector<std::string> cover_names(const std::string &list, const CoverOf &g, const std::function<bool()> &go_on) {
    struct Entry {
        std::string name, title;
    };
    std::vector<Entry> all;
    std::vector<std::string> by[3], names;  // of that sum; of that code; of that very name
    char sum[16];
    snprintf(sum, sizeof sum, " crc %08X", g.crc);
    for (size_t at = 0; at < list.size();) {
        const size_t e = std::min(list.find('\n', at), list.size());
        const std::string line = list.substr(at, e - at);
        at = e + 1;
        if (!line.rfind("\tname \"", 0)) {
            if (all.size() % 64 == 0 && go_on && !go_on()) return {};
            all.push_back({quoted(line), ""}), all.back().title = plain(all.back().name);
            if (!strcasecmp(all.back().name.c_str(), g.name.c_str())) by[2].push_back(all.back().name);
        } else if (!all.empty()) {
            if (g.code.size() == 4 && line == "\tserial \"" + g.code + "\"") by[1].push_back(all.back().name);
            else if (g.crc && line.find(sum) != line.npos) by[0].push_back(all.back().name);
        }
    }
    const auto add = [&](const std::string &n) {
        if (std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
    };
    std::vector<std::string> titles;
    for (std::vector<std::string> &v : by) {
        std::stable_sort(v.begin(), v.end(), [](const std::string &a, const std::string &b) { return region(a) < region(b); });
        for (const std::string &n : v) add(n), titles.push_back(plain(n));
    }
    if (titles.empty()) titles.push_back(plain(g.name));
    std::vector<std::string> alike;  // (another country's, when there isn't one of this)
    for (const Entry &e : all)
        if (!e.title.empty() && std::find(titles.begin(), titles.end(), e.title) != titles.end()) alike.push_back(e.name);
    std::stable_sort(alike.begin(), alike.end(), [](const std::string &a, const std::string &b) { return region(a) < region(b); });
    for (const std::string &n : alike) add(n);
    return names;
}

int find_covers(const CoverOf &g, const Get &get, const std::function<bool()> &go_on, const std::function<void(Cover &&)> &found, std::string &why) {
    Search s{get, go_on, found, why};
    g.console >= CoverOf::DS ? gametdb(g, s) : collection(g, s);
    return (int)s.had.size();
}

int first_cover(const CoverOf &g, const Get &get, const std::function<bool()> &go_on, std::string &file, std::string &why) {
    // (only a plain "it isn't here" is one: anything else is a server that can't answer now)
    const auto ask = [&](const std::string &path) {
        file.clear();
        const int s = go_on() ? get(k_collection, path, file, why) : 0;
        if (s && s != 200 && s != 404) why = std::string(k_collection) + " said " + std::to_string(s);
        return s == 200 ? 1 : s == 404 ? 0 : -1;
    };
    for (const int console : consoles_of(g)) {
        if (ask(list_path(console)) <= 0) return -1;
        // (a network that answers in everybody's place, until somebody signs in)
        if (file.find("\tname \"") == file.npos) return why = "what came isn't the collection's list", -1;
        std::vector<std::string> names = cover_names(file, g, go_on);
        if (names.size() > 8) names.resize(8);
        for (const char *kind : {"Named_Boxarts", "Named_Titles"})
            for (const std::string &n : names) {
                std::string name = file_name_of(n);
                for (int links = 0; links < 2; links++) {
                    const int r = ask(picture_path(console, kind, name));
                    if (r < 0) return r;
                    if (r && picture(file)) return 1;
                    if (!r) break;
                    if (!link(file)) return why = "what came isn't a picture", -1;
                    name = file;
                }
            }
    }
    return file.clear(), 0;
}

std::string png_of(int w, int h, const std::vector<unsigned> &px) {
    std::string raw, out("\x89PNG\r\n\x1a\n", 8);
    raw.reserve((size_t)h * (w * 4 + 1));
    for (int y = 0; y < h; y++) {
        raw += '\1';  // (each byte as what it differs from the pixel's to its left)
        const auto *const row = (const unsigned char *)&px[(size_t)y * w];
        for (int i = 0; i < w * 4; i++) raw += (char)(row[i] - (i < 4 ? 0 : row[i - 4]));
    }
    uLongf size = compressBound(raw.size());
    std::string packed(size, 0);
    if (compress2((Bytef *)packed.data(), &size, (const Bytef *)raw.data(), raw.size(), 6) != Z_OK) return "";
    packed.resize(size);
    const auto number = [](u32 v) { return std::string{(char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v}; };
    const auto part = [&](const std::string &type, const std::string &d) {
        const std::string all = type + d;
        out += number((u32)d.size()) + all + number((u32)crc32(0, (const Bytef *)all.data(), (uInt)all.size()));
    };
    part("IHDR", number((u32)w) + number((u32)h) + std::string("\x08\x06\0\0\0", 5)), part("IDAT", packed), part("IEND", "");
    return out;
}

void HttpAnswer::take(const char *p, size_t n) {
    if (done || bad) return;
    raw.append(p, n);
    if (!head) {
        const size_t end = raw.find("\r\n\r\n");
        if (end == raw.npos) return void(bad = raw.size() > 64 << 10);
        std::string h = raw.substr(0, end + 2);
        if (h.rfind("HTTP/1.", 0)) return void(bad = true);
        const int says = atoi(h.c_str() + std::min(h.find(' '), h.size()));
        if (says / 100 == 1) return raw.erase(0, end + 4), take("", 0);  // (more to come)
        status = says, head = true, at = end + 4;
        for (char &c : h) c = (char)tolower((unsigned char)c);
        const auto field = [&](const char *name) {
            const size_t a = h.find(std::string("\r\n") + name + ":");
            if (a == h.npos) return std::string();
            const size_t b = h.find_first_not_of(' ', a + strlen(name) + 3);
            return h.substr(b, h.find("\r\n", b) - b);
        };
        chunks = field("transfer-encoding") == "chunked", gzip = field("content-encoding") == "gzip", keep = field("connection") != "close";
        const std::string length = field("content-length");
        sized = !chunks && (!length.empty() || status == 204 || status == 304), size = strtoul(length.c_str(), nullptr, 10);
        if (size > 32u << 20) return void(bad = true);
    }
    if (sized && raw.size() - at >= size) return body.assign(raw, at, size), finish();
    while (chunks) {
        const size_t line = raw.find("\r\n", at);
        if (line == raw.npos) return;
        const size_t part = strtoul(raw.c_str() + at, nullptr, 16);
        if (part > 32u << 20 || body.size() > 32u << 20) return void(bad = true);
        if (raw.size() < line + 2 + part + 2) return;
        if (!part) return finish();
        body.append(raw, line + 2, part), at = line + 2 + part + 2;
    }
    if (raw.size() > 34u << 20) bad = true;
}
void HttpAnswer::closed() {
    if (done || bad) return;
    keep = false;
    if (head && !sized && !chunks) body.assign(raw, at, raw.npos), finish();
    else bad = true;
}
void HttpAnswer::finish() {
    done = true;
    raw = std::string();
    if (std::string out; gzip) bad = !gunzip(body, out), body.swap(out);
}

}  // namespace direct
