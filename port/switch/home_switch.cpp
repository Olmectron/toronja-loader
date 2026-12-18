#if defined(RECOMP_UNIVERSAL) && !defined(__SWITCH2__)
#include "home_switch.h"

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "jpeg_enc.h"
#include "rt.h"

extern char **g_argv;

namespace home_menu {
namespace {

using namespace direct;

std::string failed(const char *what, Result r) {
    char b[96];
    snprintf(b, sizeof b, "%s (error %04d-%04d)", what, 2000 + R_MODULE(r), R_DESCRIPTION(r));
    return b;
}

// The game's 48x48 icon (tiles of 8x8, RGB565 in Morton order), five times as large on the colour of its corner
Bytes picture(const Bytes &smdh) {
    Bytes px(256 * 256 * 4, 0x30), jpg;
    if (smdh.size() >= 0x24C0 + 48 * 48 * 2) {
        const auto at = [&](int x, int y, u8 *to) {
            u32 k = 0;
            for (int b = 0; b < 3; b++) k |= (x >> b & 1) << 2 * b | (y >> b & 1) << (2 * b + 1);
            const u8 *p = &smdh[0x24C0 + 2 * (((y / 8) * 6 + x / 8) * 64 + k)];
            const u32 v = p[0] | p[1] << 8;
            to[0] = (u8)((v >> 11) * 255 / 31), to[1] = (u8)((v >> 5 & 63) * 255 / 63), to[2] = (u8)((v & 31) * 255 / 31), to[3] = 255;
        };
        for (int y = 0; y < 256; y++)
            for (int x = 0; x < 256; x++) {
                const bool in = x >= 8 && x < 248 && y >= 8 && y < 248;
                at(in ? (x - 8) / 5 : 0, in ? (y - 8) / 5 : 0, &px[4 * (256 * y + x)]);
            }
    }
    jpeg_enc::encode(px.data(), 256, 256, false, 92, jpg);
    return jpg;
}

std::string author(const Bytes &d) {  // the SMDH's, in English or Japanese
    for (int lang : {1, 0}) {
        std::string s;
        for (size_t o = 8 + lang * 0x200 + 0x180, end = o + 0x80; o < end && o + 2 <= d.size(); o += 2) {
            const u16 c = d[o] | d[o + 1] << 8;
            if (!c) break;
            u8 b[4];
            const ssize_t n = utf16_to_utf8(b, &c, 1);
            if (n > 0) s.append((const char *)b, n);
        }
        if (!s.empty()) return s;
    }
    return "3ds-nx";
}

struct Ncm {
    NcmContentStorage store = {};
    NcmContentMetaDatabase db = {};
    bool on = false, has_store = false, has_db = false;
    bool open(std::string &why) {
        Result r = ncmInitialize();
        if (R_FAILED(r)) return why = failed("the console's installer didn't open", r), false;
        on = true;
        if (R_FAILED(r = ncmOpenContentStorage(&store, NcmStorageId_SdCard))) return why = failed("the card's installed titles didn't open", r), false;
        has_store = true;
        if (R_FAILED(r = ncmOpenContentMetaDatabase(&db, NcmStorageId_SdCard))) return why = failed("the card's list of titles didn't open", r), false;
        return has_db = true;
    }
    ~Ncm() {
        if (has_db) ncmContentMetaDatabaseClose(&db);
        if (has_store) ncmContentStorageClose(&store);
        if (on) ncmExit();
    }
};

NcmContentInfo info(const Nca &c) {
    NcmContentInfo i = {};
    memcpy(&i.content_id, c.id, 16);
    ncmU64ToContentInfoSize(c.file.size(), &i);
    i.content_type = c.type;
    return i;
}

bool write(NcmContentStorage &store, const Nca &c, std::string &why) {
    NcmContentId id;
    memcpy(&id, c.id, 16);
    bool there = false;
    if (R_SUCCEEDED(ncmContentStorageHas(&store, &there, &id)) && there) return true;
    NcmPlaceHolderId place;
    Result r = ncmContentStorageGeneratePlaceHolderId(&store, &place);
    if (R_SUCCEEDED(r)) r = ncmContentStorageCreatePlaceHolder(&store, &id, &place, (s64)c.file.size());
    if (R_FAILED(r)) return why = failed("the card has no place for it", r), false;
    r = ncmContentStorageWritePlaceHolder(&store, &place, 0, c.file.data(), c.file.size());
    if (R_SUCCEEDED(r)) r = ncmContentStorageRegister(&store, &id, &place);
    if (R_FAILED(r)) return ncmContentStorageDeletePlaceHolder(&store, &place), why = failed("it couldn't be written", r), false;
    return true;
}

// IApplicationManagerInterface's PushApplicationRecord (libnx doesn't have it): the title shows in the HOME menu
Result show(u64 id, const NcmContentMetaKey &key) {
    const struct {
        NcmContentMetaKey key;
        u64 storage;
    } record = {key, NcmStorageId_SdCard};
    static_assert(sizeof record == 0x18);
    const struct {
        u8 event, pad[7];
        u64 id;
    } in = {3, {}, id};  // (3: installed)
    const bool getter = hosversionAtLeast(3, 0, 0);
    Service s;
    if (getter) {
        if (const Result r = nsGetApplicationManagerInterface(&s); R_FAILED(r)) return r;
    } else s = *nsGetServiceSession_ApplicationManagerInterface();
    const Result r = serviceDispatchIn(&s, 16, in, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In}, .buffers = {{&record, sizeof record}});
    if (getter) serviceClose(&s);
    return r;
}

u64 own_id() {
    u64 id = 0;
    svcGetInfo(&id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    return id;
}

}  // namespace

bool from_icon() {
    const u64 id = own_id();
    return id >> 40 == 0x01FF3D && (id & 0xFFFF) == 0xE000;
}

bool installed(u64 game) {
    Ncm n;
    std::string why;
    const NcmContentMetaKey key = {home_id(game), 0, NcmContentMetaType_Application, NcmContentInstallType_Full, {}};
    bool there = false;
    return n.open(why) && R_SUCCEEDED(ncmContentMetaDatabaseHas(&n.db, &there, &key)) && there;
}

bool remove(u64 game, std::string &why) {
    if (own_id() == home_id(game)) return why = "this is the icon in use: open Toronja Loader from the Homebrew menu to take it away", false;
    Result r = nsInitialize();
    if (R_FAILED(r)) return why = failed("the console's list of titles didn't open", r), false;
    r = nsDeleteApplicationCompletely(home_id(game));
    nsExit();
    LOG("[home] %016llx deleted: %x\n", (unsigned long long)home_id(game), r);
    return R_SUCCEEDED(r) || (why = failed("the console didn't delete it", r), false);
}

bool install(const Game &game, std::string &why) {
    HomeKeys keys;
    if (!keys.load(k_keys)) return why = std::string("the console's own keys aren't in ") + (k_keys + 5) + ": Lockpick_RCM makes that file", false;
    Icon icon;
    icon.id = home_id(game.id), icon.name = game.name, icon.author = author(game.icon), icon.picture = picture(game.icon);
    icon.nro = g_argv && g_argv[0] ? g_argv[0] : "";
    if (icon.nro.rfind("sdmc:/", 0)) return why = "Toronja Loader isn't running from the card", false;
    icon.args = "\"" + icon.nro + "\" --game=" + hex16(game.id);
    Package p;
    if (!make_package(icon, keys, p, why)) return false;

    if (installed(game.id) && !remove(game.id, why)) return false;
    const bool ok = [&] {
        Ncm n;
        if (!n.open(why)) return false;
        std::vector<u8> meta;  // what the console keeps of the record: every content, the record's own file first
        const auto add = [&](const void *d, size_t size) { meta.insert(meta.end(), (const u8 *)d, (const u8 *)d + size); };
        const NcmContentMetaHeader h = {sizeof(NcmApplicationMetaExtendedHeader), (u16)p.contents.size(), 0, 0, 0};
        const NcmApplicationMetaExtendedHeader x = {icon.id + 0x800, 0, 0};
        add(&h, sizeof h), add(&x, sizeof x);
        for (size_t k = 0; k < p.contents.size(); k++) {
            const Nca &c = p.contents[(k + p.contents.size() - 1) % p.contents.size()];
            if (!write(n.store, c, why)) return false;
            const NcmContentInfo i = info(c);
            add(&i, sizeof i);
        }
        const NcmContentMetaKey key = {icon.id, 0, NcmContentMetaType_Application, NcmContentInstallType_Full, {}};
        Result r = ncmContentMetaDatabaseSet(&n.db, &key, meta.data(), meta.size());
        if (R_SUCCEEDED(r)) r = ncmContentMetaDatabaseCommit(&n.db);
        if (R_FAILED(r)) return why = failed("the console didn't take it", r), false;
        r = nsInitialize();
        if (R_SUCCEEDED(r)) r = show(icon.id, key), nsExit();
        if (R_FAILED(r)) return why = failed("the HOME menu didn't take it", r), false;
        return true;
    }();
    LOG("[home] %016llx: %s\n", (unsigned long long)icon.id, ok ? "installed" : why.c_str());
    if (ok) return true;
    std::string gone;
    if (installed(game.id)) remove(game.id, gone);
    // the same thing as a file, for another installer
    const std::string file = "sdmc:/3ds-nx/" + hex16(game.id) + " HOME icon.nsp";
    if (write_file(file, p.nsp.data(), p.nsp.size())) why += ". It is on the card as " + file.substr(5) + ", for another installer";
    return false;
}

}  // namespace home_menu
#endif
