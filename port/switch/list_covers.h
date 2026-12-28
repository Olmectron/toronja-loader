// The pictures the Game Boys' games have in the list. Their files have none, so it is their box's: it comes from the net by itself while the
// list is on the screen, and stays on the card; or the one the player chose in its place. Until there is one, the last thing seen of the game.
#pragma once
#include <string>
#include <vector>

#include "../direct/cover.h"
#include "../direct/home_picture.h"

namespace list_covers {

struct Game {
    std::string path;
    direct::CoverOf::Console console;
};

// Everything is done by a thread of its own, which runs between begin() and end(): the list never waits for it, whatever the net does
class Covers {
public:
    Covers();
    ~Covers();  // (ends it)
    void games(std::vector<Game> list);  // while it doesn't run: the list is another one
    void begin(bool net);                // net: what the card lacks is looked for
    void end();                          // at once, in the middle of anything
    // The one the cursor is on (-1: another console's): it and the ones around it are the first. What there is for the list to show: false when
    // there is nothing. A picture with no pixels: the game goes back to what it had (it is far from the cursor, and the memory is for others)
    void around(int game);
    bool next(int &game, direct::Shot &picture);

private:
    struct In;
    In *in;
};

std::string file(const std::string &game);  // the game's picture on the card, "" if it has none
bool keep(const std::string &game, const direct::Shot &picture);  // the player's choice

}  // namespace list_covers
