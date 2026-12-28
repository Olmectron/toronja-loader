# Files and folders

## Where your games are looked for

| Folder | |
|---|---|
| `/3ds-nx/roms` | The usual one |
| `/roms/3ds`, `/roms/n3ds`, `/3ds`, `/cias` | Used by other programs, looked in too |
| `/roms/nds`, `/roms/ds`, `/nds`, `/roms` | DS games only (`.nds`), two levels down |
| `/roms`, `/gba`, `/gbc`, `/gb` | Game Boy, Color and Advance games only |
| `/3ds-nx/games` | What the program installed itself |
| The ones in `/3ds-nx/folders.txt` | Yours |

Each is looked through with its folders, **three levels** down. A game, its update and its DLC may be in different folders.

**A game somewhere else?** In the list, press **−  Files**: go through the card (or a USB drive) from its root.

- **A** on a file opens that game, and its folder is looked in from then on.
- **Y** in a folder adds it without opening anything.

Both write a line in `/3ds-nx/folders.txt`, which can be edited by hand:

```
folder = /backup/my 3ds games
folder = usb:/3ds
```

Files taken: `.3ds`, `.cci`, `.cxi` and `.cia`, `.nds` for the DS's, and `.gba`, `.gbc` and `.gb`, in any of those folders. Not taken: `.3dsx` (3DS homebrew), and files in a `.zip` or
`.7z`, except the Game Boys' in a folder called `gba`, `gbc` or `gb`.

On a FAT32 card a file can't be larger than 4 GB; no 3DS game is.

## What the program writes

| Folder | What | Safe to delete |
|---|---|---|
| `/3ds-nx/games/<title id>/` | The game's program, its translated code (`code.nxm`) and, when it was installed, its decrypted copy | Yes, except a decrypted copy (`.3ds`, `.cia`) whose original is gone. The rest is made again |
| `/3ds-nx/saves/<title id>/` | **Your saves**, and `log.txt` | **No** |
| `/3ds-nx/saves/ds/`, `saves/gba/`, `saves/gb/` | **Your saves** of those consoles' games | **No** |
| `/3ds-nx/gba/` | The Game Boys' games: **their saved states**, and what was chosen in their menu | Only what you don't want |
| `/3ds-nx/launch/<title id>.txt` | The game's settings | Yes: back to the defaults |
| `/3ds-nx/games/<name>/` | A DS game's settings, its own layouts and its log | Yes: back to the defaults |
| `/3ds-nx/layouts/` | Your screen layouts for every game (`3ds.txt`, `ds.txt`) and their `pictures` | Yes: only yours are lost |
| `/3ds-nx/filters/` | The picture filters, and yours | Yes: the eleven that come with the program are written again |
| `/3ds-nx/icons/` | Nothing: it is where **your** pictures for [the HOME menu's icons](HOME-menu-icon.md) go | They are yours |
| `/3ds-nx/covers/` | The Game Boys' games' [pictures in the list](GBA-games.md#the-list), one for each, called as the game's file; `none.txt`: which ones have no cover on the net | Yes: covers are looked for again. The ones you chose are lost |
| `/3ds-nx/theme.txt` | The menus' colours and how the list shows the games | Yes: back to the white one |
| `/3ds-nx/groups.txt` | [Your folders in the list](List-and-themes.md#folders-of-yours) | Yes: the games go back to the list |
| `/3ds-nx/cache/`, `dksh/`, `dksh2/`, `mesa_cache/` | Shaders already made | Yes: short stutters until they are made again |
| `/3ds-nx/system_archives/` | [The 3DS's own files](System-files.md) | Some games stop without them |
| `/3ds-nx/keys/` | [What opens encrypted files](Encrypted-games.md) | Yes, once everything is installed |

`<title id>` is 16 digits, always the **game's** (it begins with `00040000`), also for its update's and DLC's files. `<name>` comes from the file's name: how it is made, and
all about saves, in [Saves](Saves.md).

A game that isn't installed is read from its file, where it is: the `.3ds` has to stay. Only a few MB of it are copied.

## When a game is prepared again

Preparing takes seconds (up to about a minute for the largest games on a Switch 1). It is done once, and again when:

- its update is turned on or off, or a newer one is copied (on a USB drive, it is noticed when the list is opened);
- a mod that changes its code is turned on or off;
- a new version of Toronja Loader needs it;
- one of its files was changed, moved or renamed (if its code is the same, the translated code is kept).
