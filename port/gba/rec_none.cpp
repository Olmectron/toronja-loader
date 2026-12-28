// A build with no translator (this machine's processor isn't AArch64, or it wasn't asked for): the interpreters do everything.
#include "gb.h"
#include "gba.h"

namespace gbx {
bool rec_strict = true;  // (linked consoles compare their machines)
void code_quit() {}
void rec_gba_open(Gba &, const std::string &) {}
void rec_gba_close(Gba &) {}
void rec_gba_wrote(Gba &, u32, u32) {}
void rec_gba_forget(Gba &) {}
void rec_gba_here(Gba &) {}
bool rec_gba_run(Gba &) { return false; }
void rec_gba_stats(Gba &) {}
void rec_gba_dump(Gba &, u32, const char *) {}
void rec_gb_open(Gb &, const std::string &) {}
void rec_gb_close(Gb &) {}
void rec_gb_here(Gb &) {}
bool rec_gb_run(Gb &) { return false; }
void rec_gb_mapped(Gb &) {}
void rec_gb_stats(Gb &) {}
void rec_gb_dump(Gb &, u32, const char *) {}
}  // namespace gbx
