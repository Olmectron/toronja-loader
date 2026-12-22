# Toronja Loader: the wiki

One program for every 3DS game: it finds your game files on the SD card (or a USB drive), prepares a game the first time, in seconds, and
plays it. Nothing is made on a PC.

> [!IMPORTANT]
> Use dumps of games you own, made by you. No game, key or console file is part of this project.

| Page | What it answers |
|---|---|
| [Get started](Get-started.md) | The first game, the folders, the optional files from your 3DS |
| [What works](Features.md) | Every feature, and where saves, mods, cheats and the rest go |
| [With the PC tool](PC-tool.md) | What 3ds-nx's tool adds: layouts, shaders made ahead, saves |
| [DS games](DS-games.md) | `.nds` files, in the same list |
| [Files and folders](Files-and-folders.md) | Where everything goes on the card, and what the program writes |
| [Updates and DLC](Updates-and-DLC.md) | How they must be to be recognised (no structure is needed), and how they are matched to their game |
| [Encrypted games](Encrypted-games.md) | Yellow games, the files from your 3DS, installing |
| [3DS system files](System-files.md) | The shared font and the Mii data: why some games stop without them |
| [Mods, textures, cheats and layouts](Mods.md) | Where each goes, and what wins when two change the same thing |
| [An icon in the HOME menu](HOME-menu-icon.md) | Switch only: what it needs, and `prod.keys` (needed for nothing else) |
| [USB drive](USB-drive.md) | Playing from a USB drive |
| [From nx2-flow](nx2-flow.md) | The plugin, its options, going back |
| [Settings](Settings.md) | Each game's settings, and the arguments other programs can give |
| [Problems](Problems.md) | What each message means |

What has been tried on a console, and what hasn't: [the table of checks](../universal-nro.md#what-there-is-now).

## The shortest way

1. Copy `toronja-loader.nro` to `/switch/toronja-loader/` on the card.
2. Copy your **decrypted** games (`.3ds`, `.cci`, `.cxi`, `.cia`), with their updates and DLC (`.cia`), to `/3ds-nx/roms/`.
3. Open the Homebrew menu **with full memory** (hold R while opening a game, not from the album), start Toronja Loader, choose a game.

The file's name doesn't matter. What a file is comes from what is inside it.
