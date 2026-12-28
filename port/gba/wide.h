// More of the game than its screen shows (an experiment: it can only guess). The consoles keep in memory little more than what is seen, and
// a game puts each piece there as its camera comes near. So what each background showed is remembered as it goes by, by its place in that
// background's own world (its scroll added up), and drawn around the game's picture, which stays as it is, in the middle:
//   - a place not seen yet is black; seen ones show as they were, with today's colours, and what is animated there goes on;
//   - a background that never gets new pieces as it moves (a sky, a room that fits) repeats, or is all there from the start;
//   - a new place (a door, a cut) begins another map; the ones before are kept, and known again by what is seen;
//   - sprites that the screen's edge cuts are drawn whole. Those outside of it aren't anywhere: a game hides them itself.
// Only the plain backgrounds, not turned ones nor bitmaps.
#pragma once
#include "common.h"

#include <memory>
#include <unordered_map>

namespace gbx {
struct Gba;
struct Gb;

struct Wide {
    Wide(int in_w, int in_h, int w, int h);
    ~Wide();
    const u32 *picture() const { return out.data(); }
    int w, h;
    void forget();  // (another game's state was loaded, or it began again: nothing goes on from before)

    // ---- from the consoles, as each line and each picture ends
    void line(const Gba &g, u32 y, const u8 *mask);  // mask: 240 of them, null: no windows
    void frame(const Gba &g, const u32 *pic);
    void line(const Gb &g, u32 y);
    void frame(const Gb &g, const u32 *pic);

    struct Tile {
        u32 look = 0;    // of its pixels and colours: 0, not known
        u16 entry = 0, gen = 0;
        u8 px[64];       // colours, 0: see-through
    };
    struct Source;       // where a frame's tiles come from

  private:
    static constexpr int k_side = 16;  // tiles
    struct Chunk {
        Tile t[k_side * k_side];
    };
    struct Sheet {       // a place's map
        std::unordered_map<u32, std::unique_ptr<Chunk>> chunks;
        bool streamed = false;
        int min_x = 0, max_x = 0, min_y = 0, max_y = 0;  // where the camera has been, in pixels
        u32 used = 0;
        int known = 0;
    };
    struct Undo {
        int x, y;
        Tile was;
        u32 frame;
    };
    struct Layer {
        std::vector<std::unique_ptr<Sheet>> sheets;  // the first is the present one
        std::vector<Undo> undo;
        std::vector<u16> map;       // the console's, as it was
        u32 last_look[1024] = {};
        u16 gen[1024] = {};
        bool moving[1024] = {};     // an animated tile
        int x = 0, y = 0, sx = 0, sy = 0;  // the camera there; the registers
        bool has = false;
        u32 began = 0, moved_at = 0;
        float drift = 0;
    };
    Layer layers[4];
    int in_w, in_h, ox, oy;
    u32 frames = 0;
    int chunks = 0;
    std::vector<u32> out;
    struct Line {
        u16 ctl, cnt[4], hofs[4], vofs[4];
        u8 ml, mr;
    } lines[160];
    u8 mt[240], mb[240];
    bool windows = false;
    struct ObjPx {
        s16 x;
        u8 prio, mix;
        u32 c;
    };
    std::vector<std::vector<ObjPx>> objs;

    static u32 key(int cx, int cy) { return (u32)(cx & 0xffff) << 16 | (cy & 0xffff); }
    static const Tile *find(const Sheet &s, int x, int y);
    Tile &at(Sheet &s, int x, int y);
    void learn(Layer &l, Source &s, int n);
    bool match(const Sheet &s, const std::vector<Tile> &seen, const std::vector<s16> &px, const std::vector<s16> &py, int *dx, int *dy) const;
    void trim();
    void draw(Source &s, const u32 *pic);
};

}  // namespace gbx
