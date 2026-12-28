// The second DS at a console (second.h)
#ifndef DS_SEAT  // (one of these for both: core.h)
#include "second.h"
#include "wifi_link.h"

#include <new>
#include <stdlib.h>
#include <string.h>

namespace ds {
namespace {
bool copy_file(const std::string &from, const std::string &to) {
    FILE *in = fopen(from.c_str(), "rb");
    if (!in) return false;
    FILE *out = fopen(to.c_str(), "wb");
    char b[4096];
    bool ok = out != nullptr;
    for (size_t n; ok && (n = fread(b, 1, sizeof b, in)) > 0;) ok = fwrite(b, 1, n, out) == n;
    fclose(in);
    if (out) ok = !fclose(out) && ok;
    if (out && !ok) remove(to.c_str());
    return ok;
}
bool there(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb");
    if (f) fclose(f);
    return f != nullptr;
}
}  // namespace

Ds *second_open(Ds &first, const std::string &save) {
    // (what reset() asks for, and the translator: were there no room, they would end the program)
    void *room = malloc(k_second_bytes);
    if (!room) return nullptr;
    free(room);
    Ds *const d = new (std::nothrow) Ds();
    if (!d) return nullptr;
    d->rom.share(first.rom);
    save_flush(first);
    if (save != first.save_path && !there(save) && !there(save + ".old") && copy_file(first.save_path, save)) log("[ds] the second DS's save begins as the first's\n");
    if (first.dsi) {  // (a DSi's own game: another DSi, and its private save)
        std::string err;
        const std::string of = first.save_path + ".private", to = save + ".private";
        if (save != first.save_path && !there(to) && !there(to + ".old")) copy_file(of, to);
        core(1).dsi_load(*d, &err);
    }
    d->save_path = save;
    d->language = first.language, d->log_level = first.log_level;
    memcpy(d->mac, first.mac, 6), memcpy(d->nick, first.nick, sizeof d->nick);
    d->mac[5] ^= 0x10;
    int n = 0;  // (its name: the first's with a 2 after it)
    const int most = (int)(sizeof d->nick / sizeof d->nick[0]);
    while (n < most && d->nick[n]) n++;
    n = n > most - 1 ? most - 1 : n;
    d->nick[n] = '2';
    if (n + 1 < most) d->nick[n + 1] = 0;
    if (bool *const mine = core(1).jit_wanted) *mine = *core(0).jit_wanted;
    link::net::want(link::NOTHING);  // (other consoles: not while there are two here)
    core(1).reset(*d);
    d->sys_cycles = first.sys_cycles;
    dshere::open();
    log("[ds] a second DS\n");
    return d;
}

void second_close(Ds *d) {
    if (!d) return;
    const Core &c = core(1);
    c.save_flush(*d);
    c.finish3d(*d);
    c.wifi_quit();
    dshere::close();
    c.jit_quit(*d);
    for (u8 *p : {d->main_ram, d->swram, d->wram7, d->itcm, d->dtcm, d->palette, d->oam, d->vram, d->bios9, d->bios7}) free(p);
    for (Cpu *k : {&d->c9, &d->c7}) free(k->pt), free(k->ptx);
    free(d->f2d), free(d->sent);
    delete d;
    log("[ds] one DS again\n");
}

void seats_begin() { dshere::picture_begins(); }
void seat_frame(int seat, Ds &d) {
    core(seat).run_frame(d);
    dshere::picture_ends(seat);
}
}  // namespace ds
#endif
