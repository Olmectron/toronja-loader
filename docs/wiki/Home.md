# Toronja Loader: the wiki

One program for your own 3DS, DS, Game Boy Advance, Game Boy Color and Game Boy games: it finds their files on the SD card (or a USB drive) and plays them. A 3DS game is
prepared the first time, in seconds. Nothing is made on a PC.

It is made for the Switch and the Switch 2. There is an **experimental** program [for Windows](Windows.md) too.

> [!IMPORTANT]
> Use dumps of games you own, made by you. No game, key or console file is part of this project.

### Begin

| Page | What it answers |
|---|---|
| [Get started](Get-started.md) | The first game, the folders, the optional files from your 3DS |
| [On Windows](Windows.md) | The experimental program for a PC: what it needs, its keys, what it doesn't have |
| [What works](Features.md) | Every feature, and where saves, mods, cheats and the rest go |
| [Problems](Problems.md) | What each message means, and the logs |

### Each console's games

| Page | What it answers |
|---|---|
| [DS games](DS-games.md) | `.nds` files, a DSi's own games too: where they go, their buttons, their saves |
| [Game Boy, Color and Advance games](GBA-games.md) | `.gb`, `.gbc` and `.gba` files: the same, states, covers |
| [Updates and DLC](Updates-and-DLC.md) | 3DS: how they must be to be recognised (no structure is needed), and how they are matched to their game |
| [Encrypted games](Encrypted-games.md) | Yellow games, the files from your 3DS, installing; the Game Boy Advance's of the 3DS's shop; encrypted `.nds` files |
| [3DS system files](System-files.md) | The shared font and the Mii data: why some games stop without them |

### While playing

| Page | What it answers |
|---|---|
| [Playing with others](Multiplayer.md) | 3DS, DS and Game Boy games between consoles, with no router or in one network |
| [Several players at one console](One-console.md) | Two to four Game Boys or two DSs in one console: controllers, screens, saves |
| [The game on another console](Toronja-Link.md) | Toronja Link: a 3DS or DS game seen and played from another Switch |
| [A Game Boy Advance on a GameCube](Cachalote.md) | With Cachalote on another console |
| [Saves](Saves.md) | Where they are, copies, slots, bringing yours from a 3DS or another program |
| [Graphics options](Graphics.md) | Resolution, the picture to the TV, FSR, frames in between, filters and yours |
| [Screen layouts](Screen-layouts.md) | Where the two screens go, your own, a picture around them |
| [Controls](Controls.md) | Every button, and what can be changed |
| [Mods, textures, cheats and layouts](Mods.md) | 3DS: where each goes, and what wins when two change the same thing |

### The program

| Page | What it answers |
|---|---|
| [The games' list and its colours](List-and-themes.md) | Five ways to show it, themes, colours of your own |
| [Files and folders](Files-and-folders.md) | Where everything goes on the card, and what the program writes |
| [An icon in the HOME menu](HOME-menu-icon.md) | Switch only: what it needs, and `prod.keys` (needed for nothing else) |
| [USB drive](USB-drive.md) | Playing from a USB drive |
| [From nx2-flow](nx2-flow.md) | The plugin, its options, going back |
| [With the PC tool](PC-tool.md) | What 3ds-nx's tool adds: shaders made ahead, layouts with the mouse, saves |
| [Settings](Settings.md) | Where they are kept, and the arguments other programs can give |

What has been tried on a console, and what hasn't: [the table of checks](../universal-nro.md#what-there-is-now).

## The shortest way

1. Copy the `switch` folder of [the release's zip](https://github.com/Olmectron/toronja-loader/releases) to the root of the card.
2. Copy your games to `/3ds-nx/roms/`: `.3ds`, `.cci`, `.cxi` and `.cia` (**decrypted**, with their updates and DLC), `.nds`, `.gba`, `.gbc` and `.gb`.
3. Open the Homebrew menu **with full memory** (hold R while opening a game, not from the album), start Toronja Loader, choose a game.

The file's name doesn't matter. What a file is comes from what is inside it.
