# Toronja Loader

One program for the Switch and the Switch 2 that plays **your own** Nintendo 3DS, DS, Game Boy Advance, Game Boy Color and Game Boy
games straight from their files: put a `.3ds`, `.cia`, `.nds`, `.gba`, `.gbc` or `.gb` on the card and choose it. The first time, the
console prepares a 3DS game in a few seconds to a minute; after that it starts at once, as the others always do. No PC is needed.

**[Download](https://github.com/Olmectron/toronja-loader/releases)** · **[Get started](docs/wiki/Get-started.md)** · **[Play with others](docs/wiki/Multiplayer.md)** · **[All the pages](docs/wiki/Home.md)**

There is also a program [for Windows](docs/wiki/Windows.md), **experimental**, for 3DS and DS games.

> [!WARNING]
> Unofficial software, provided "as is", with no warranty of any kind. Back up your SD card and your saves first, and use
> only dumps of games you own. It includes no games, keys or Nintendo files.

## Quick start

1. Download the zip of your console, Switch or Switch 2, from the [releases](https://github.com/Olmectron/toronja-loader/releases) and copy its `switch` folder to the root of the card.
2. Copy your games (`.3ds`, `.cci`, `.cxi`, `.cia`), with their updates and DLC, to `/3ds-nx/roms/`. DS games
   (`.nds`) and the Game Boys' (`.gba`, `.gbc`, `.gb`) go there too, or in `/roms/nds/`, `/roms/gba/`, `/roms/gbc/` and `/roms/gb/`.
3. Open the Homebrew menu **with full memory** (hold R while opening a game), start Toronja Loader and choose a game.

The whole of it, with the optional files from your 3DS: **[Get started](docs/wiki/Get-started.md)**. On a PC: **[On Windows](docs/wiki/Windows.md)** (experimental).

The zip also has, in the same folder, **Toronja Link**, which shows a game on another console and plays it from there ([source](https://github.com/Olmectron/toronja/tree/link-touch/tools/gameshare/receiver-nx)), and **Toronja Transfer**,
which sends large files from a PC to the card over the network ([source](https://github.com/Olmectron/toronja/tree/main/tools/transfer-nx)).

**To update**, copy the new `switch` folder over the old one: games, saves and settings stay. To play with others, all the consoles need the same version.

## What each console's games have

| | 3DS | DS | Game Boy, Color, Advance |
|---|---|---|---|
| They start | The first time, after being prepared for seconds to a minute; then at once | At once | At once, with no BIOS |
| Resolution of the 3D | Up to 5x, and 9x on a Switch 2 | Up to 6x | – |
| Filters, a picture around the screen, 16:9 | Yes | Yes | Yes |
| [Screen layouts](docs/wiki/Screen-layouts.md), yours too | Yes | Yes | One screen: its size |
| Language to choose | Yes | Yes | The game's own |
| [Saves](docs/wiki/Saves.md) | Nine slots | One | One, and saved states |
| Mods, textures, cheats | Yes | – | – |
| With other consoles | Yes | Yes | Yes, the link cable |
| [Several at one console](docs/wiki/One-console.md) | – | Two | Four Advances, or two Game Boys |
| On another console's screen, with [Toronja Link](docs/wiki/Toronja-Link.md) | Yes | Yes | – |
| An icon in the HOME menu (Switch only) | Yes | Yes | Yes |
| On Windows (experimental) | Yes | Yes | – |

DS and Game Boy games are still in development.

## What it does

**3DS games**
- Games, updates and DLC from the card or a USB drive; encrypted ones too, with your own 3DS's keys. A Game Boy Advance game in a `.cia` of the 3DS's shop is taken out of it, to play with the others.
- Mods, texture packs, cheats and a search to make your own, 16:9 for the games of every console (an experiment) and patches for some, amiibo, the Switch's own Miis, nine save slots a game.
- Drawn at up to 5x on a Switch and 9x on a Switch 2, FSR 1, dynamic resolution, frames in between.

**DS games** (still in development)
- Both screens, touch, sound, their saves and the 3D at up to 6x.
- The [DSi's own games](docs/wiki/DS-games.md#dsi-games) too, as `.nds` files or inside a `.cia` of the 3DS's shop (new).

**Game Boy, Game Boy Color and Game Boy Advance games** (still in development)
- Saved states, fast forward, buttons to choose, their covers in the list, files inside a `.zip` or a `.7z`.

**All of them**
- [Local multiplayer between consoles](docs/wiki/Multiplayer.md), with no router or in the same network: the 3DS's local play, the DS's wireless and the Game Boys' link cable.
- [Several players at one console](docs/wiki/One-console.md), each with a controller and a save: up to four Game Boy Advances, two Game Boys or two DSs. A single Joy-Con is enough for each.
- A Game Boy Advance can be plugged to a GameCube's game run by [Cachalote](docs/wiki/Cachalote.md) on another console.
- A 3DS or DS game can be seen and played from another console, with [Toronja Link](docs/wiki/Toronja-Link.md).
- Picture at the television's size: up to 1080p on a Switch and 4K on a Switch 2.
- [Screen layouts](docs/wiki/Screen-layouts.md): ten, and your own, made on the console over the running game, with a picture around the screens.
- [Picture filters](docs/wiki/Graphics.md#picture-filters): eleven, and your own.
- A list with one console's games at a time, a search, your own folders, five views, themes and your own colours, touch in every menu, and [icons in the HOME menu](docs/wiki/HOME-menu-icon.md) (Switch only).
- A plugin for nx2-flow: the 3DS's games on its shelf, with their banners and settings.

Everything, and where each thing goes on the card: **[What works](docs/wiki/Features.md)**.

## The wiki

| | |
|---|---|
| **Begin** | [Get started](docs/wiki/Get-started.md) · [What works](docs/wiki/Features.md) · [Problems, and games that go slowly](docs/wiki/Problems.md) |
| **Each console's games** | [DS games](docs/wiki/DS-games.md) · [Game Boy, Color and Advance games](docs/wiki/GBA-games.md) · 3DS: [Updates and DLC](docs/wiki/Updates-and-DLC.md), [Encrypted games](docs/wiki/Encrypted-games.md), [System files](docs/wiki/System-files.md) |
| **Playing with others** | [Between consoles](docs/wiki/Multiplayer.md) · [Several at one console](docs/wiki/One-console.md) · [The game on another console: Toronja Link](docs/wiki/Toronja-Link.md) · [A Game Boy Advance on a GameCube, with Cachalote](docs/wiki/Cachalote.md) |
| **Saves** | [Where they are, copies, bringing yours](docs/wiki/Saves.md) |
| **The game's menu** | [Graphics options](docs/wiki/Graphics.md) · [Screen layouts](docs/wiki/Screen-layouts.md) · [Controls](docs/wiki/Controls.md) · [Mods, textures, cheats](docs/wiki/Mods.md) |
| **On a PC** | [On Windows](docs/wiki/Windows.md) (experimental) |
| **The program** | [The list and its colours](docs/wiki/List-and-themes.md) · [Files and folders](docs/wiki/Files-and-folders.md) · [Icon in the HOME menu](docs/wiki/HOME-menu-icon.md) · [USB drive](docs/wiki/USB-drive.md) · [From nx2-flow](docs/wiki/nx2-flow.md) · [With the PC tool](docs/wiki/PC-tool.md) · [Settings](docs/wiki/Settings.md) |

## Shaders: the first time is heavier

A port made on a PC with 3ds-nx's tool carries its shaders already compiled. Toronja Loader has no PC behind it, so the
first time a 3DS game shows something new there is a short pause while the console compiles its shader. Shaders are kept, and they can be copied from another console or made on a PC:
[Shaders](docs/wiki/PC-tool.md#shaders).

## The same folders as 3ds-nx

Toronja Loader is [3ds-nx](https://github.com/Olmectron/3ds-nx)'s runtime (its GPU, audio and services) with no game
inside, and its translator made to run on the console. The DS's and the Game Boys' runtimes are its own, and translate their code as they play too. It keeps 3ds-nx's folders on the card (`/3ds-nx/...`), so saves,
mods, textures, cheats and shaders are shared with ports made by its PC tool, and the tool works on the same card.

## Building

    python tools/switch/build_switch.py --universal --target switch --backend both
    python tools/switch/build_switch.py --universal --target switch2 --backend both

The NROs are `build_switch/universal/universal.nro` and `build_switch/switch2/universal/universal.nro`.

The Windows program (experimental), on Windows with MSYS2's MinGW-w64 (`mingw-w64-x86_64-gcc` and `mingw-w64-x86_64-zlib`):

    python tools/pc/build_pc.py

It is `out/pc/toronja-loader.exe`, one file with no libraries beside it.
[`docs/universal-nro.md`](docs/universal-nro.md) has how it works and what was measured.

## Licence

EUPL 1.2 ([LICENSE](LICENSE)); the rest in [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md). The HOME menu icon's program
is nx-hbloader (ISC, `port/direct/home_hbloader.txt`).
