// The host's amiibo reader, for nfc:u (services/misc.cpp). A port with a reader of its own defines these; misc.cpp has weak defaults
// with no reader at all, which a game sees as a reader no figure is ever put on. No kernel types here, so any port file can include it.
//
// Threads: scan() and poll() are called with the kernel lock held and must come back at once (a reader of the port's own does the slow
// talking to the hardware). The app area calls are made with the kernel lock released (run_blocked) and may take as long as the figure
// takes to be written, a second or so; they must still come back, with an error, when the figure is gone or the reader stops answering.
#pragma once
#include <cstdint>

namespace amiibo {

constexpr uint32_t APP_AREA_SIZE = 0xD8;

// One figure as the reader read it, in the 3DS's terms: what GetAmiiboConfig, GetAmiiboSettings, GetIdentificationBlock and GetTagInfo
// answer with.
struct Figure {
    uint8_t uid[10] = {};
    uint8_t uid_len = 0;
    // identification block (the figure's read-only pages)
    uint8_t character[3] = {};  // game and character id, as the tag holds them, then the variant
    uint8_t series = 0;
    uint16_t model_number = 0;
    uint8_t type = 0;  // 0 figure, 1 card, 2 yarn
    uint8_t version = 0;
    // settings: what the console that set the figure up wrote (registered false: never set up, and the rest is empty)
    bool registered = false;
    uint8_t mii[0x60] = {};       // the owner's Mii, 3DS format with its CRC, as the tag holds it
    uint16_t name[11] = {};       // UTF-16, host order, 0-terminated
    uint8_t font_region = 0;
    uint16_t setup_year = 0;
    uint8_t setup_month = 0, setup_day = 0;
    // config
    uint16_t write_year = 0;
    uint8_t write_month = 0, write_day = 0;
    uint16_t write_counter = 0;
    // the application area: whether one exists and, if the reader could see it without opening it, whose and what's in it
    bool app_area_exists = false;
    bool app_area_known = false;  // access_id and app_area are filled in
    uint32_t access_id = 0;
    uint8_t app_area[APP_AREA_SIZE] = {};
};

// What the app area calls come back with
enum Result { OK = 0, NEED_CREATE, ACCESS_ID_MISMATCH, ALREADY_CREATED, GONE, IO_ERROR };

// (lock held) The game is looking for a figure (true) or no longer is: a reader is turned on only between the two.
void scan(bool on);
// (lock held) The figure on the reader now, if any. `serial` changes with every figure put on (0: none yet), so the same figure taken
// off and put back reads as a new one.
bool poll(Figure *out, uint32_t *serial);
// (lock released) The application area of the figure `serial`, opened with this access id: its 0xD8 bytes into out.
Result open_app_area(uint32_t serial, uint32_t access_id, uint8_t *out);
// (lock released) Writes the whole application area of the figure `serial` back to it (open with this access id).
Result write_app_area(uint32_t serial, uint32_t access_id, const uint8_t *data, uint32_t size);
// (lock released) Creates the figure's application area for this access id, with this data, and writes it.
Result create_app_area(uint32_t serial, uint32_t access_id, const uint8_t *data, uint32_t size);

// (lock released, on a thread of its own) The game started the 3DS's "amiibo Settings" to have a figure never set up given its owner and
// nickname: the host's own settings for that, if it has them. It comes back when the player is done there, true if it ran at all. The
// game then scans the figure again.
bool settings(bool figure_not_set_up);

}  // namespace amiibo
