// The 3DS's own files that games ask the console for (its shared font, the Mii data, the bad-word list): from what GodMode9 copied off
// the player's 3DS (the folders 0004009b and 000400db of its CTRNAND's title folder) into 3ds-nx/system_archives/<title id>.romfs, once.
// What builder/dumps.py's import_system_archives does on the PC.
#pragma once
#include "title.h"

namespace direct {

// Looks in /3ds-nx/system_archives, /3ds-nx/keys, /3ds-nx and /gm9/out/3ds-nx, /gm9/out for those two folders, as they are on a 3DS. Returns how many were made now
int bring_system_files(const Folders &folders, const Keys &keys);
std::string missing_system_files(const Folders &folders);  // of the two that games stop without, in words; "" if both are there
// The open stand-ins (third_party/open_system_archives: a font, Mii data, the list of countries and the bad-word list, none of them
// Nintendo's) written to <card>/3ds-nx/system_archives/open, where a game gets them while the 3DS's own aren't on the card (the
// runtime's system_archive_path). Returns how many were written now
int put_open_system_files(const std::string &card);

}  // namespace direct
