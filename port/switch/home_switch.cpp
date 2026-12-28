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

// IApplicationManagerInterface, for two commands of it libnx doesn't have
struct Titles {
    Service s = {};
    const bool own = hosversionAtLeast(3, 0, 0);
    Result opened = 0;
    Titles() {
        if (own) opened = nsGetApplicationManagerInterface(&s);
        else s = *nsGetServiceSession_ApplicationManagerInterface();
    }
    ~Titles() {
        if (own && R_SUCCEEDED(opened)) serviceClose(&s);
    }
};

// PushApplicationRecord: the title shows in the HOME menu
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
    Titles t;
    if (R_FAILED(t.opened)) return t.opened;
    return serviceDispatchIn(&t.s, 16, in, .buffer_attrs = {SfBufferAttr_HipcMapAlias | SfBufferAttr_In}, .buffers = {{&record, sizeof record}});
}

// InvalidateApplicationControlCache. The console keeps an icon's name, its picture and what it asks for apart from its files, and would go on
// using them for one that is put again: with another name it still had the old one
Result forget(u64 id) {
    Titles t;
    return R_FAILED(t.opened) ? t.opened : serviceDispatchIn(&t.s, 404, id);
}

u64 own_id() {
    u64 id = 0;
    svcGetInfo(&id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
    return id;
}

}  // namespace

bool from_icon() { return is_home_id(own_id()); }

std::string author(const Bytes &d) {  // the SMDH's, in English or Japanese
    for (int lang : {1, 0}) {
        u16 in[0x41] = {};  // (it reads until a zero)
        u8 out[0x40 * 3 + 1] = {};
        for (size_t i = 0, o = 8 + lang * 0x200 + 0x180; i < 0x40 && o + 2 <= d.size(); i++, o += 2) in[i] = d[o] | d[o + 1] << 8;
        if (utf16_to_utf8(out, in, sizeof out - 1) > 0) return (const char *)out;
    }
    return "Toronja Loader";
}

bool installed(u64 id) {
    Ncm n;
    std::string why;
    const NcmContentMetaKey key = {id, 0, NcmContentMetaType_Application, NcmContentInstallType_Full, {}};
    bool there = false;
    return n.open(why) && R_SUCCEEDED(ncmContentMetaDatabaseHas(&n.db, &there, &key)) && there;
}

bool remove(u64 id, std::string &why) {
    if (own_id() == id) return why = "this is the icon in use: open Toronja Loader from the Homebrew menu to take it away", false;
    Result r = nsInitialize();
    if (R_FAILED(r)) return why = failed("the console's list of titles didn't open", r), false;
    r = nsDeleteApplicationCompletely(id);
    forget(id);
    nsExit();
    LOG("[home] %016llx deleted: %x\n", (unsigned long long)id, r);
    return R_SUCCEEDED(r) || (why = failed("the console didn't delete it", r), false);
}

bool install(const Shortcut &s, const std::vector<unsigned> &picture, std::string &why) {
    HomeKeys keys;
    if (!keys.load(k_keys)) return why = std::string("the console's own keys aren't in ") + (k_keys + 5) + ": Lockpick_RCM makes that file", false;
    Icon icon;
    icon.id = s.id, icon.wireless = home_wireless(s.id), icon.name = s.name, icon.author = s.author;
    jpeg_enc::encode((const u8 *)picture.data(), 256, 256, false, 92, icon.picture);
    icon.nro = g_argv && g_argv[0] ? g_argv[0] : "";
    if (icon.nro.rfind(CARD "/", 0)) return why = "Toronja Loader isn't running from the card", false;
    icon.args = "\"" + icon.nro + "\" --game \"" + s.game + "\"";
    Package p;
    if (!make_package(icon, keys, p, why)) return false;

    if (installed(s.id) && !remove(s.id, why)) return false;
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
        if (R_SUCCEEDED(r)) r = show(icon.id, key), LOG("[home] what was kept of it forgotten: %x\n", forget(icon.id)), nsExit();
        if (R_FAILED(r)) return why = failed("the HOME menu didn't take it", r), false;
        return true;
    }();
    LOG("[home] %016llx: %s\n", (unsigned long long)icon.id, ok ? "installed" : why.c_str());
    if (ok) return true;
    std::string gone;
    if (installed(s.id)) remove(s.id, gone);
    // the same thing as a file, for another installer
    const std::string file = CARD "/3ds-nx/" + hex16(s.id) + " HOME icon.nsp";
    if (write_file(file, p.nsp.data(), p.nsp.size())) why += ". It is on the card as " + file.substr(5) + ", for another installer";
    return false;
}

}  // namespace home_menu
#endif
