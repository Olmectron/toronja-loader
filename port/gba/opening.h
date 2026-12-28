// A game's icon, which its file doesn't have: pictures of how it begins, its title screen the first. The game runs by itself with no save,
// nothing of it is heard or written, and it isn't the one played after.
#pragma once

struct GbaOpening {
    void *to;
    // one of the pictures, w x h, 0xAABBGGRR; the first is the one most like a title screen, the rest in the order they come up
    void (*take)(void *to, const unsigned *px, int w, int h);
    bool (*go_on)(void *to, int percent);  // now and then: false stops it, and what was seen so far is what there is
    // which game it is, before anything else: an Advance game's four letters ("" for the others), and its file's CRC-32, out of its archive
    void (*known)(void *to, const char *code, unsigned crc);
};
// path: a game's file. False: it can't be opened
extern "C" bool gba_opening(const char *path, const GbaOpening *o);
// The game in an archive, by the archive's own lists (nothing is unpacked): its file's name and its CRC-32. False: it isn't one
extern "C" bool gba_archive(const char *path, char *name, int size, unsigned *crc);
