# Problems

| What you see | What it is |
|---|---|
| "This needs the console's full memory" | The Homebrew menu was opened from the album. Open it holding R on a game |
| A game isn't in the list | It is in none of [the folders](Files-and-folders.md): press **−** and look for it |
| Its update isn't shown under it | [Another region's](Updates-and-DLC.md#how-they-are-matched), or deeper than three folders |
| A yellow game | [Encrypted](Encrypted-games.md): A installs it, or says what is missing |
| "this game's seed (seeddb.bin)" is missing | That 3DS never had the game installed: see [the files](Encrypted-games.md#the-files-from-your-3ds) |
| "No shared font of your 3DS on the card" | [The 3DS's system files](System-files.md). Only some games need them |
| "The game stopped" as it starts | If it mentions the shared font, the same. Else send the log it names |
| "Is the card full?" | Installing needs room for a copy of the game, and for the translated code (20 to 250 MB) |
| A short pause when something is first seen | A shader being made. It is kept: the next time there is none |
| "The USB drive isn't answering" | Put it back in: [the game goes on](USB-drive.md#while-playing) |
| The USB drive is "in use by another program" | Close the program from HOME and open it again |
| A setting comes back by itself | [nx2-flow has another value for it](nx2-flow.md#the-options) |

## The logs

| File | What |
|---|---|
| `/3ds-nx/saves/<title id>/log.txt` | The last time the game was played |
| `/3ds-nx/boot.txt` | How far the last start went, before a game's log begins |
| `/3ds-nx/hang.txt` | Where the threads were, if it stopped answering |

They have no keys in them, but they do have the names of your game files.
