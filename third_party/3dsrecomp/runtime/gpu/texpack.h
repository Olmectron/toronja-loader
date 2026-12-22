// Texture packs made for Citra, Azahar and Toronja: PNG pictures named by the hash of the texture they replace, loaded from a folder at
// start (texpack.cpp). The GPU backends show a replacement in place of the game's texture once it's decoded; the CPU rasterizer keeps
// sampling the game's own (TexEntry::lv), whose size it relies on.
#pragma once

#include <atomic>
#include <vector>

#include "rt.h"

namespace gpu {

struct TexEntry;

struct TexReplLevel {
    u32 w = 0, h = 0;
    std::vector<u32> data;  // RGBA8 packed as TexImage's: r | g<<8 | b<<16 | a<<24, row 0 = bottom
};

// A replacement picture: one per level-0 hash, kept for the session; its pixels come and go (decoded on the pack's thread, dropped
// over the memory budget, least recently used first, and decoded again when wanted)
struct TexRepl {
    enum : int { Unloaded, Queued, Ready, Failed };
    u64 hash = 0;
    u32 file = 0;                // the picture's path (texpack.cpp's list)
    std::vector<s32> mip_files;  // levels 1.. of their own (packs with skip_mipmap false), -1: made from the level above
    u32 levels = 1;              // as the game's texture has
    std::atomic<int> state{Unloaded};
    std::vector<TexReplLevel> lv;  // written by the pack's thread before state turns Ready; read and dropped on the GPU thread only
    u64 bytes = 0;
    u64 last_use = 0;
};

extern bool g_texpack;     // a pack folder exists for this game: its index is being made or is made (texpack_tick)
extern u32 g_texpack_gen;  // 1 once the index is made: entries looked up before then look again

// Per texture list, on the GPU thread: the first call looks for the pack folder (RECOMP_TEXTURE_DIRS) and starts the pack's thread.
// True once, when the index has just been made: the cache's entries must be checked again (texcache_new_epoch marks them stale).
bool texpack_tick();
// The entry's levels hashed as the pack names them and looked up: e.repl set (nullptr if none), e.repl_gen = g_texpack_gen.
// p: the texture's bytes in guest memory, all levels.
void texpack_find(TexEntry &e, const u8 *p);
// For a GPU backend about to upload an entry: its replacement when it's decoded (marked used), else nullptr (and queued for decoding).
const TexRepl *texpack_acquire(TexRepl *r);

// The game is closing: nothing more is decoded (a long queue kept the pack's thread at work past the time given to it)
void texpack_stop();

// For tests: a level's hash under either scheme (new: the guest bytes as they are; old: as Citra's decoder lays them out, linear)
u64 texpack_level_hash(const u8 *src, u32 w, u32 h, u32 fmt, bool new_hash);

}  // namespace gpu
