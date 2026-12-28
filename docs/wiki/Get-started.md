# Get started

> [!IMPORTANT]
> Use dumps of games you own, made by you. No game, key or console file is part of this project.

## 1. The program

1. Download the zip of your console from the [releases](https://github.com/Olmectron/toronja-loader/releases): there is one for the Switch and another for the Switch 2.
2. Copy its `switch` folder to the root of the console's card. The program ends up in `/switch/toronja-loader/toronja-loader.nro`.

**To update**, do the same over the one before: games, saves and settings stay. The first start of each 3DS game after it can take a little longer, once.

On a PC: [On Windows](Windows.md) (experimental).

## 2. Your games

Copy them to **`/3ds-nx/roms/`**. These are looked in too, three folders deep:

| Folder | |
|---|---|
| `/3ds-nx/roms` | The usual one |
| `/roms/3ds`, `/roms/n3ds`, `/3ds`, `/cias` | Used by other programs |
| The ones in `/3ds-nx/folders.txt` | Yours: add one from the list with **−  Files** (the card or a USB drive) |

Files taken: `.3ds`, `.cci`, `.cxi` and `.cia`. A game's update and DLC are `.cia` files in any of those folders; they
are matched to their game by themselves ([Updates and DLC](Updates-and-DLC.md)). The file's name doesn't matter.

**DS games** are `.nds` files, in those same folders or in `/roms/nds`, and so are the DSi's own. They are in the same list, marked **DS**, and need
nothing from your 3DS, unless they are encrypted: [DS games](DS-games.md).

**Game Boy, Color and Advance games** are `.gb`, `.gbc` and `.gba` files, in those same folders or in `/roms/gb`, `/roms/gbc` and
`/roms/gba`: [Game Boy games](GBA-games.md).

## 3. Play

Open the Homebrew menu **with full memory** (hold R while opening a game, not from the album), start Toronja Loader and
choose a game.

| Button | In the list |
|---|---|
| A | Start the game |
| X | Its options: update, DLC, mods, installing, its icon, its picture, its folder |
| Y | Settings: how the list looks, its colours, looking for games again |
| ZL, ZR | [One console's games, or all](List-and-themes.md#one-consoles-games) |
| Left stick pressed | Search by name |
| Right stick pressed | [Another way to show the list](List-and-themes.md) |
| − | Files: the card or a USB drive |
| + | Leave |

The first time, the game is prepared: seconds, up to about a minute for the largest ones on a Switch. Then a screen with
the game's settings, and the game. Inside the game, **+ and − together** open the menu.

## Optional: the files from your 3DS

With **decrypted** games, the program starts and plays without anything else. A few files from your own 3DS make it
complete, and they are worth getting once:

| What | What it is for | Without it |
|---|---|---|
| The 3DS's system files (the shared font, the Mii data and a few more) | Games draw their text and Miis with them | An open stand-in is used: the game starts, with another typeface and plainer Miis |
| Its keys (`boot9.bin` and others) | Playing **encrypted** games, updates and DLC (yellow in the list) | Encrypted files can't be opened. Decrypted ones need no key |
| `seeddb.bin` | Encrypted games bought in the eShop from 2015 on | Those games ask for their seed |

One GodMode9 script gets all of them:

1. Take `3ds-nx-keys.gm9` (the program leaves it at `/3ds-nx/3ds-nx-keys.gm9` on the Switch's card; there is one in
   Spanish) and copy it to `/gm9/scripts/` on the **3DS's** card.
2. On the 3DS, open GodMode9 (hold START while turning it on), HOME, `Scripts`, `3ds-nx-keys`. It only reads the console.
3. Copy the `3ds-nx` folder it makes to the root of the **Switch's** card.

The Switch's own `prod.keys` is **not** needed to play: only for [an icon in the HOME menu](HOME-menu-icon.md).

They are your console's own files: don't share them. More about each: [3DS system files](System-files.md),
[Encrypted games](Encrypted-games.md).

## Next

- [What works](Features.md): every feature, and where saves, mods and cheats go.
- [Graphics options](Graphics.md), [Screen layouts](Screen-layouts.md) and [Controls](Controls.md): what the game's menu has.
- [Playing with others](Multiplayer.md): between consoles, with no router or in the same network. [Several at one console](One-console.md) too.
- [Saves](Saves.md): where they are, keeping a copy, bringing yours from elsewhere.
- [With the PC tool](PC-tool.md): shaders made ahead, layouts with the mouse, saves.
- [Problems](Problems.md): what each message means.
