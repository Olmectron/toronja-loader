# What works

Everything Toronja Loader does, and where each thing goes on the card. `<TITLE ID>` is the game's own 16 digits (it begins
with `00040000`), also for its update's and DLC's things.

What has been tried on a console and what hasn't: [the table of checks](../universal-nro.md#what-there-is-now).

## Where everything goes

| What | Where on the card |
|---|---|
| The program | `/switch/toronja-loader/toronja-loader.nro` |
| Games, updates, DLC | `/3ds-nx/roms`, `/roms/3ds`, `/roms/n3ds`, `/3ds`, `/cias`, and the folders in `/3ds-nx/folders.txt` |
| DS games | The same folders, `/roms/nds`, `/roms/ds`, `/nds` and `/roms`: [DS games](DS-games.md) |
| **Saves** | `/3ds-nx/saves/<TITLE ID>/` (slots 2 to 9 in `slot2/` to `slot9/` there) |
| A game's settings | `/3ds-nx/launch/<TITLE ID>.txt` |
| Mods to turn on and off | `/3ds-nx-mods/<TITLE ID>/<a name>/`, or a `.zip` there |
| A mod that is always on | `/3ds-nx/mods/<TITLE ID>/` |
| Texture packs | `/3ds-nx/textures/<TITLE ID>/`, or `/3ds-nx/load/textures/<TITLE ID>/` |
| Cheats | `/3ds-nx/cheats/<TITLE ID>.txt`, or `/3ds-nx/cheats/<TITLE ID>/cheats.txt` |
| Screen layouts of your own | `/3ds-nx/games/<TITLE ID>/layouts.txt` |
| Your 3DS's system files | `/3ds-nx/system_archives/` |
| Your 3DS's keys | `/3ds-nx/keys/` |
| Compiled shaders | `/3ds-nx/dksh/` (Switch), `/3ds-nx/dksh2/` (Switch 2), `/3ds-nx/cache/<TITLE ID>/` |
| What was prepared of each game | `/3ds-nx/games/<TITLE ID>/` |
| Logs | `/3ds-nx/saves/<TITLE ID>/log.txt`, `/3ds-nx/boot.txt` |

They are 3ds-nx's folders: a port made with [its PC tool](PC-tool.md) of the same game uses the same saves, mods,
textures, cheats and shaders. More: [Files and folders](Files-and-folders.md).

## Games

- `.3ds`, `.cci`, `.cxi` and `.cia` files, read where they are: only a few MB are copied.
- The game's code is translated on the console the first time (seconds, up to about a minute), and kept.
- **Updates and DLC** as `.cia`, matched to their game by themselves and turned off in the game's options:
  [Updates and DLC](Updates-and-DLC.md).
- **Encrypted** games, updates and DLC, seeds included: a decrypted copy is made with your own 3DS's keys:
  [Encrypted games](Encrypted-games.md).
- **A USB drive**, read only: [USB drive](USB-drive.md).
- **3DS system files** from your console, or open stand-ins when they aren't there: [3DS system files](System-files.md).
- Switch: **an icon in the HOME menu** for a game, from its options. It is the only thing that needs the console's
  `prod.keys`: [An icon in the HOME menu](HOME-menu-icon.md).

Not taken: `.3dsx` homebrew, DSiWare, files inside a `.zip` or `.7z`, Luma plugins (`.3gx`).

## Saves

Nine slots a game, chosen on the screen before the game: each is a separate save. A game's saves are the same with or
without its update, and the same a 3ds-nx port of it uses. They are plain files: copy the game's folder to keep them.

## Mods, textures, cheats

- **Mods** as made for Luma3DS or an emulator: RomFS files and patches, `code.ips`, `code.bps`, `code.bin`,
  `exheader.bin`, CRO modules, textures. In a folder or a `.zip`; a mod with several versions asks which one.
- **Texture packs** in Citra's and Azahar's format.
- **Cheats** in the usual text format, each turned on in the game's menu, and a search of the game's memory to make
  your own.
- **16:9 patches** inside the program for some games: two more layouts, and the patch is on only in those.

How each is laid out, and which wins: [Mods, textures, cheats and layouts](Mods.md).

## Picture

- **Renderers.** Switch 2: drako3d (the default), OpenGL over Vulkan, or the CPU. Switch: deko3d (the default) or
  OpenGL. Chosen on the screen before the game.
- **Resolution** 1x to 5x the 3DS's, one for handheld and one for docked. Without a choice: 2x and 3x on a Switch,
  3x and 4x on a Switch 2.
- **Dynamic resolution** (off by default): the resolution chosen is kept while the GPU can, and only the top screen's 3D scene
  goes down in small steps where it can't, to 75% or 50% of it at the least.
- **Screen layouts:** ten every game has, and your own. Two of them are **Hybrid** (the top screen large, and both small beside it)
  and **Overlay** (the bottom screen small over a corner of the top one: its size, opacity and corner are in the menu, **Screens**).
  **R3** goes to the next one, and its name shows in a corner.
- **FSR 1** upscaling, and **frames in between** (30, 60, or up to 120 on a Switch 2's 120 Hz screen).
- The game's **3D banner** and jingle on the screen before it.

**The first time is heavier than with a PC-made port**, which carries its shaders compiled: see
[Shaders](PC-tool.md#shaders) for copying them from another console or making them on a PC.

## Controls

| Switch | 3DS |
|---|---|
| A B X Y, D-pad, L R | The same |
| + / − | Start / Select |
| Left / right stick | Circle Pad / C-stick |
| Touch screen | Bottom screen |
| L3 (left stick click) | A pointer for the bottom screen: the **right** stick moves it, ZR touches |
| R3 (right stick click) | Next screen layout |
| + and − together | The menu. Held for 6 seconds: close the game |
| Joy-Con 2 as a mouse (Switch 2) | Moves the pointer |

In the game's menu, **Controls**, you can also:

- give any button of the 3DS to another of the console's, a stick's click included;
- choose a button, or several held together, to go to the next layout, swap the two screens, close or open the 3DS's lid, turn the pointer
  on or open the menu (the game no longer gets a button that is alone there);
- close and open the **lid**, for a game that asks for it. Putting the console to sleep and waking it counts as
  closing and opening it too (**Console's sleep closes it** turns that off); going to the HOME menu doesn't.

The 3DS's **Play Coins** can be changed in the menu, **General**. Every game shares them.

What each stick's click does (the pointer, the next layout, the menu, the screens swapped, the lid, or nothing) and which stick moves the pointer are
chosen in the game's menu, **Controls**. Motion controls work. **New 3DS mode** (the screen before the game, Controls) is for a game that needs the second stick
or ZL and ZR.

## Playing with others

- **Local play:** games with local wireless multiplayer, Download Play rooms included, between consoles that each run
  the game. The game's menu, Multiplayer:
  - **Local wireless:** the consoles find each other with no router. Both must have opened the Homebrew menu over the
    same Switch game.
  - **Same network:** consoles on the same Wi-Fi or LAN.
- **Screen sharing** with [Toronja Link](https://github.com/Olmectron/toronja/releases): another console shows the
  game's screens and plays with its own controller, touch, motion and amiibo reader.

Between consoles running Toronja Loader or 3ds-nx ports, not with a real 3DS. There is no online play: Nintendo's
servers for the 3DS are closed.

## Miis and amiibo

- **Miis:** a game that asks for the console's Miis gets the ones of **the Switch's own Mii editor**; the first is the
  player's. Drawing them uses the [Mii data](System-files.md) of your 3DS, or its stand-in.
- **amiibo:** when the game looks for one, the reader opens: hold the figure to the right Joy-Con's stick or the middle
  of the Pro Controller. What the game saves to the figure is written to it.

## Menus

- **The screen before the game:** save slot, language, renderer, resolution (and dynamic resolution), layout, FSR, frames in between, cheats,
  what to show while playing (frame rate, resolution, clocks and load). It can be turned off; holding **B** while a game
  starts shows it again.
- **The menu in the game** (+ and −): the same and more, each kept for the game, with **Restore default options**. It
  shows the clocks it recommends for the game and never changes them: that is left to a tool such as sys-clk.
- Every setting by name: [Settings](Settings.md).

## With other programs

- **nx2-flow:** a plugin puts the games on its shelf, with banner, jingle and every setting, and closing a game goes
  back to it: [From nx2-flow](nx2-flow.md).
- **Arguments** for any program that wants to start a game: `--game`, `--return`, `--update`, `--dlc`, `--wide`,
  `--options`, `--set`: [Settings](Settings.md#arguments).
- **3ds-nx's PC tool** works on the same card: [With the PC tool](PC-tool.md).
