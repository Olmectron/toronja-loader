# Problems

| What you see | What it is |
|---|---|
| "This needs the console's full memory" | The Homebrew menu was opened from the album. Open it holding R on a game |
| A game isn't in the list | It is in none of [the folders](Files-and-folders.md): press **−** and look for it |
| Its update isn't shown under it | [Another region's](Updates-and-DLC.md#how-they-are-matched), or deeper than three folders |
| A yellow game | [Encrypted](Encrypted-games.md): A installs it, or says what is missing |
| "The start of this game's program is still encrypted" | A DS or DSi game that needs one file from your console: [which one](Encrypted-games.md#ds-and-dsi-games) |
| "this game's seed (seeddb.bin)" is missing | That 3DS never had the game installed: see [the files](Encrypted-games.md#the-files-from-your-3ds) |
| "No shared font of your 3DS on the card" | [The 3DS's system files](System-files.md). Only some games need them |
| "The game stopped" as it starts | If it mentions the shared font, the same. Else send the log it names |
| "Is the card full?" | Installing needs room for a copy of the game, and for the translated code (20 to 250 MB) |
| A short pause when something is first seen | A shader being made. It is kept: the next time there is none |
| "The USB drive isn't answering" | Put it back in: [the game goes on](USB-drive.md#while-playing) |
| The USB drive is "in use by another program" | Close the program from HOME and open it again |
| Consoles that don't find each other | [What to look at](Multiplayer.md#if-they-dont-find-each-other) |
| A save brought from elsewhere isn't there | Its name or its place: [Saves](Saves.md#if-the-game-doesnt-find-it) |
| A game in another language | The game's menu, **General, Game language**, and start it again. One without yours is in English, or in what its region has |
| A DS or Game Boy Advance game with a white or black screen from the start | Its file may be cut or damaged: compare its size with a new dump. If it is right, send its log |
| A game says that the emulator isn't supported (Game Boy Advance) | The menu, **Advanced options, Simulate a real GBA**, and start it again |
| A filter makes the game slow | [Its row](Graphics.md#picture-filters) says how much it takes: choose a lighter one |
| A setting comes back by itself | [nx2-flow has another value for it](nx2-flow.md#the-options) |

The Windows program has [its own list](Windows.md#if-something-fails).

## If a game goes slowly

**General, Show FPS** and **Show clocks and load** in the game's menu say what is short. In this order:

| | |
|---|---|
| Only the first minutes, or in each new place | Shaders being made, once: it goes away by itself |
| The GPU near 100% | **Graphics**: a lower **Resolution**, no **Picture filter** or a lighter one, no **FSR**, or **Dynamic resolution** (3DS) |
| Frames in between | They cost GPU time too: off |
| The processor near 100%, in the hands | The console runs slower there: try it in the dock. The menu says which clocks it recommends for a 3DS game; changing them is for another tool |
| Two DSs, or several Game Boys, at one console | Each is a whole console more: lower **Resolution** for the DSs |
| By the network with others | Everybody goes at the pace of the slowest: [Playing with others](Multiplayer.md#ds-games) |

A game made for 30 frames a second shows 30: it isn't slow.

## The logs

| File | What |
|---|---|
| `/3ds-nx/saves/<title id>/log.txt` | The last time the game was played |
| `/3ds-nx/games/<name>/log.txt` | The same, for a DS game |
| `/3ds-nx/gba/<name>/log.txt`, `/3ds-nx/gba/log.txt` | The same, for a Game Boy, Color or Advance game |
| `/3ds-nx/boot.txt` | How far the last start went, before a game's log begins |
| `/3ds-nx/hang.txt` | Where the threads were, if it stopped answering |

They have no keys in them, but they do have the names of your game files.
