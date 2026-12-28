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
| Game Boy, Color and Advance games | The same folders, `/roms/gb`, `/roms/gbc`, `/roms/gba` and `/roms`: [Game Boy games](GBA-games.md) |
| **Saves** | `/3ds-nx/saves/<TITLE ID>/` (slots 2 to 9 in `slot2/` to `slot9/` there) |
| A game's settings | `/3ds-nx/launch/<TITLE ID>.txt` |
| Mods to turn on and off | `/3ds-nx-mods/<TITLE ID>/<a name>/`, or a `.zip` there |
| A mod that is always on | `/3ds-nx/mods/<TITLE ID>/` |
| Texture packs | `/3ds-nx/textures/<TITLE ID>/`, or `/3ds-nx/load/textures/<TITLE ID>/` |
| Cheats | `/3ds-nx/cheats/<TITLE ID>.txt`, or `/3ds-nx/cheats/<TITLE ID>/cheats.txt` |
| Screen layouts of your own | `/3ds-nx/layouts/3ds.txt` and `ds.txt` for every game, `/3ds-nx/games/<TITLE ID>/layouts.txt` for one |
| Pictures around the screens | `/3ds-nx/layouts/pictures/` |
| Picture filters | `/3ds-nx/filters/` |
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
- Switch: **an icon in the HOME menu** for a game of any of the consoles, from its options (**X**), with the name and the picture you choose: its icon, its cover from the net, its title screen or yours. It is the only thing that needs the console's
  `prod.keys`: [An icon in the HOME menu](HOME-menu-icon.md).

Not taken: `.3dsx` homebrew, files inside a `.zip` or `.7z` (but the Game Boys'), Luma plugins (`.3gx`).

## Saves

A 3DS game has nine slots, chosen on the screen before the game: each is a separate save. A game's saves are the same with or
without its update, and the same a 3ds-nx port of it uses. DS and Game Boy games have one save, a `.sav`, and the Game Boys' saved states besides.
All are plain files: where they are, and how to bring yours from a 3DS or another program, in [Saves](Saves.md).

## Mods, textures, cheats

- **Mods** as made for Luma3DS or an emulator: RomFS files and patches, `code.ips`, `code.bps`, `code.bin`,
  `exheader.bin`, CRO modules, textures. In a folder or a `.zip`; a mod with several versions asks which one.
- **Texture packs** in Citra's and Azahar's format.
- **Cheats** in the usual text format, each turned on in the game's menu, and a search of the game's memory to make
  your own.
- **16:9** for the games of every console: more of the game at the sides (an experiment), or the picture stretched.
- **16:9 patches** inside the program for some 3DS games: two more layouts, and the patch is on in those, and in every layout with **16:9, wider view**.

How each is laid out, and which wins: [Mods, textures, cheats and layouts](Mods.md).

## Picture

All the options, one by one: [Graphics options](Graphics.md). Where the screens go: [Screen layouts](Screen-layouts.md).

- **Renderers.** Switch 2: drako3d (the default), OpenGL over Vulkan, or the CPU. Switch: deko3d (the default) or
  OpenGL. Chosen on the screen before the game.
- **Picture at the television's size:** up to 1080p on a Switch and 4K on a Switch 2, by itself (**Picture to the TV** holds it at
  another). Handheld, the console's screen's own: 720p and 1080p. Not with the Switch's OpenGL renderer, which stays at 720p.
- **Resolution** 1x to 5x the 3DS's (to 9x on a Switch 2), one for handheld and one for docked. Without a choice: 2x and 3x on a Switch,
  3x and 4x on a Switch 2.
- **Dynamic resolution** (off by default): the resolution chosen is kept while the GPU can, and only the top screen's 3D scene
  goes down in small steps where it can't, to 75% or 50% of it at the least.
- **Screen layouts:** ten every game has, and your own. Two of them are **Hybrid** (the top screen large, and both small beside it)
  and **Overlay** (the bottom screen small over a corner of the top one: its size, opacity and corner are in the menu, **Screens**).
  **R3** goes to the next one, and its name shows in a corner.
- **Layouts made on the console**, over the running game, for every game or for one, with a **picture around the screens** if you like:
  its holes are found and the screens go into them ([layouts](Screen-layouts.md)). DS games have them too.
- **Picture filters**: eleven (a tube television, scanlines, a portable's LCD, a dot matrix, a portable in the shade or in the sun, toy bricks, a
  painting...), and your own from `/3ds-nx/filters`. A filter takes FSR 1's place. On a Switch some are heavy for a game that is at its limit:
  the filter's row says which, and while the game runs, how much of the graphics chip's time the chosen one takes ("Measured now").
- **FSR 1** upscaling, and **frames in between** (30, 60, or up to 120 on a Switch 2's 120 Hz screen).
- The game's **3D banner** and jingle on the screen before it.

**The first time is heavier than with a PC-made port**, which carries its shaders compiled: see
[Shaders](PC-tool.md#shaders) for copying them from another console or making them on a PC.

## Controls

For the other consoles' games too, and all that can be changed: [Controls](Controls.md).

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

The 3DS's, the DS's and the Game Boys' games, and how the consoles meet: [Playing with others](Multiplayer.md).

- **Local play:** games with local wireless multiplayer, a 3DS's Download Play rooms included, between consoles that each run
  the game. The game's menu, Multiplayer:
  - **Local wireless (LDN):** the consoles find each other with no router. Both must have opened the Homebrew menu over the
    same Switch game.
  - **Local network:** consoles on the same Wi-Fi or LAN.
- **The Game Boys' link cable**, which connects by itself, and a [GameCube's game with an Advance](Cachalote.md), with Cachalote.
- **[Several players at one console](One-console.md)**: up to four Game Boy Advances, two Game Boys or two DSs, with a controller, a part of the screen and a save each.
- **[Toronja Link](Toronja-Link.md)**, for 3DS and DS games: another console shows the game's screens and plays it with its own controller, touch, motion and amiibo reader.

Between consoles running Toronja Loader or 3ds-nx ports, not with a real 3DS. There is no online play: Nintendo's
servers for the 3DS are closed.

## Miis and amiibo

- **Miis:** a game that asks for the console's Miis gets the ones of **the Switch's own Mii editor**; the first is the
  player's. Drawing them uses the [Mii data](System-files.md) of your 3DS, or its stand-in.
- **amiibo:** when the game looks for one, the reader opens: hold the figure to the right Joy-Con's stick or the middle
  of the Pro Controller. What the game saves to the figure is written to it.

## Menus

- **The games' list**, five ways: a list, a grid, small icons, a carousel, and with the chosen game's details beside it. The right stick
  pressed goes to the next one; **Y** opens its settings. Everything in it can be touched.
- **[Themes](List-and-themes.md)** for every menu (the list, the screen before a game, the menus in it): white, grapefruit, red, pink, green, blue, purple,
  dark and night blue, or **your own colours**: the background, the main one, the second one and that of the values. The texts take the
  shade that can be read over them.
- **The game's language:** the console's own unless you choose another, and English where the game's region doesn't have it. In the screen before a 3DS game, and in the
  menu of 3DS and DS games (**General, Game language**). The Game Boys had no language of their own: their games ask for it, if they have several.
- **The screen before the game:** save slot, language, renderer, resolution (and dynamic resolution), layout, FSR, filter, frames in between, cheats,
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
