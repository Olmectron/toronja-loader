# Toronja Loader

One program for the Switch and the Switch 2 that plays **your own** Nintendo 3DS and DS games straight from their files: put
a `.3ds`, `.cia` or `.nds` on the card and choose it. The first time, the console prepares a 3DS game in a few seconds to a
minute; after that it starts at once, as a DS game always does. No PC is needed.

> [!WARNING]
> Unofficial software, provided "as is", with no warranty of any kind. Back up your SD card and your saves first, and use
> only dumps of games you own. It includes no games, keys or Nintendo files.

## Quick start

1. Copy `toronja-loader.nro` to `/switch/toronja-loader/` on the card.
2. Copy your games (`.3ds`, `.cci`, `.cxi`, `.cia`), with their updates and DLC, to `/3ds-nx/roms/`. DS games
   (`.nds`) go there too, or in `/roms/nds/`.
3. Open the Homebrew menu **with full memory** (hold R while opening a game), start Toronja Loader and choose a game.

The whole of it, with the optional files from your 3DS: **[Get started](docs/wiki/Get-started.md)**.

## What it does

- Games, updates and DLC from the card or a USB drive; encrypted ones too, with your own 3DS's keys.
- Mods, texture packs, cheats, your own screen layouts, and 16:9 patches for some games.
- Local play between consoles, amiibo, the Switch's own Miis, nine save slots a game.
- Resolution up to 5x, FSR 1, frames in between, a menu inside the game.
- A plugin for nx2-flow: the games on its shelf, with their banners and settings.

Everything, and where each thing goes on the card: **[What works](docs/wiki/Features.md)**.

## The wiki

| Page | |
|---|---|
| [Get started](docs/wiki/Get-started.md) | The first game, the folders, the files from your 3DS |
| [What works](docs/wiki/Features.md) | Every feature, and where saves, mods, cheats and the rest go |
| [With the PC tool](docs/wiki/PC-tool.md) | What 3ds-nx's tool adds: layouts, shaders made ahead, saves, sending |
| [DS games](docs/wiki/DS-games.md) | `.nds` files: where they go, their buttons and their saves |
| [Files and folders](docs/wiki/Files-and-folders.md) | Where games are looked for, and what the program writes |
| [Updates and DLC](docs/wiki/Updates-and-DLC.md) | How they must be to be recognised: no structure, only the right region |
| [Encrypted games](docs/wiki/Encrypted-games.md) · [3DS system files](docs/wiki/System-files.md) | |
| [Mods, textures, cheats and layouts](docs/wiki/Mods.md) · [Settings](docs/wiki/Settings.md) | |
| [An icon in the HOME menu](docs/wiki/HOME-menu-icon.md) | Switch only. The one thing that needs `prod.keys`, and how to get it |
| [USB drive](docs/wiki/USB-drive.md) · [From nx2-flow](docs/wiki/nx2-flow.md) · [Problems](docs/wiki/Problems.md) | |

## Shaders: the first time is heavier

A port made on a PC with 3ds-nx's tool carries its shaders already compiled. Toronja Loader has no PC behind it, so the
first time a game shows something new there is a short pause while the console compiles its shader. Shaders are kept, and they can be copied from another console or made on a PC:
[Shaders](docs/wiki/PC-tool.md#shaders).

## The same folders as 3ds-nx

Toronja Loader is [3ds-nx](https://github.com/Olmectron/3ds-nx)'s runtime (its GPU, audio and services) with no game
inside, and its translator made to run on the console. It keeps 3ds-nx's folders on the card (`/3ds-nx/...`), so saves,
mods, textures, cheats and shaders are shared with ports made by its PC tool, and the tool works on the same card.

## Building

    python tools/switch/build_switch.py --universal --target switch --backend both
    python tools/switch/build_switch.py --universal --target switch2 --backend both

The NROs are `build_switch/universal/universal.nro` and `build_switch/switch2/universal/universal.nro`.
[`docs/universal-nro.md`](docs/universal-nro.md) has how it works and what was measured.

## Licence

EUPL 1.2 ([LICENSE](LICENSE)); the rest in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md). The HOME menu icon's program
is nx-hbloader (ISC, `port/direct/home_hbloader.txt`).
