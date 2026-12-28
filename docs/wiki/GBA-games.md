# Game Boy, Game Boy Color and Game Boy Advance games

`.gb`, `.gbc` and `.gba` files are in the same list as the 3DS's games, each marked **GB**, **GBC** or **GBA**. Once a game has been played,
its icon is the last thing seen of it.

> **Still in development.** Keep a copy of your saves.

## Where they go

In any folder where [3DS games are looked for](Files-and-folders.md) (`/3ds-nx/roms` is the usual one), or in `/roms/gba`, `/roms/gbc`,
`/roms/gb`, `/gba`, `/gbc` or `/gb`. In folders with those last names (`gba`, `gbc`, `gb`), games inside a `.7z` or a `.zip` are taken too.
They start at once, and no file of a console is needed (no BIOS).

## Playing

| Button | |
|---|---|
| A, B, L, R, the D-pad or the left stick | The game's |
| + / − | START / SELECT |
| X, Y | A and B, pressed again and again |
| ZR, ZL | Fast forward: while held, or until pressed again |
| Left stick pressed, and ZR or ZL | Save a state, or load it |
| **+ and − together** | The menu |

All of them can be changed in the menu, **Controls**: one button, or several held together ([Controls](Controls.md#game-boy-color-and-advance-games)). Closing the game goes back
to the list.

The menu has the same sections as the [3DS's](Settings.md) and the DS's games: **General** (**Show FPS**, **Show clocks and load** and **Restore default options** are there), **Graphics**, **Screens**, **Controls**,
**Saved states**, **Multiplayer** and **Advanced options**. There is no language there: these consoles had none, and a game with several asks for it itself.

## The list

These games have no icon in their files, so the list shows their box's picture. With internet it comes by itself, a game after another, while
the list is on the screen, and stays on the card in `/3ds-nx/covers`: it is looked for only once. Without it, or for a game that has none, the
list shows the last thing you saw of the game, as before.

- **X** on a game, **Change its picture in the list**: its other covers, its title screen and how it begins, the last thing seen of it, its saved
  states, its name in letters, or a picture of yours from `/3ds-nx/icons`.
- A PNG or JPEG file called as the game's, copied to `/3ds-nx/covers`, is its picture too.
- **Y  Settings, Games list, Covers from the internet**: off, nothing is looked for. On a Switch 2 it is off until you turn it on.

The covers are the [libretro-thumbnails](https://github.com/libretro-thumbnails) collection's, asked for by the name of the game's release. Nothing
else is sent.

On a Switch (the first one), **X** on a game in the list also puts [an icon of it in the HOME menu](HOME-menu-icon.md), with its cover, its
title screen or the picture you choose.

## The picture

- **Screens, Screen size**: as large as fits, whole multiples of its pixels, all of the screen with the edges cut, and 2, 3 or 4 of the screen's pixels each.
- **Screens, Picture around it**: one of yours, from `/3ds-nx/layouts/pictures` (PNG, JPEG or BMP). The game goes in its largest hole. One for the
  Advance's games and another for the Game Boy's.
- **Graphics, Picture filter**: the [same ones](Graphics.md#picture-filters) as for the other consoles' games, and yours in `/3ds-nx/filters`.
- **Graphics, Colours** and **Lines between pixels**: as its console's own screen showed them.
- **Graphics, [Aspect ratio](Graphics.md#aspect-ratio)**: the screen's own, 16:9 or 4:3. **16:9, wider view** (an experiment): the places the game has already
  shown stay drawn around its screen, up to 640x360. **Stretched**: the same picture, wider.

## Playing with others

**By itself:** when a game asks for its link cable, Toronja looks for other consoles that ask for it too, and links them. It takes some seconds, there is nothing to choose, and
nobody's game begins again. Up to four Advances, or two Game Boys.

Also in the menu, **Multiplayer**: several players at one console, with the screen divided, and rooms made by hand. And a [GameCube's game](Cachalote.md), run by Cachalote on
another console, can have this one as its Advance.

All of it, and what the consoles need: **[Playing with others](Multiplayer.md#game-boy-games)**.

## Its files

| | |
|---|---|
| `/3ds-nx/saves/gba/<name>.sav`, `/3ds-nx/saves/gb/<name>.sav` | The save, as other programs have it: copy one from elsewhere there, with that name |
| `/3ds-nx/gba/<name>/` | Its saved states, and what was learned of its code |
| `/3ds-nx/gba/options.txt`, `keys.txt` | What was chosen in the menu, for every game |
| `/3ds-nx/gba/log.txt`, `/3ds-nx/gba/<name>/log.txt` | What happened the last time, to send with a report |

`<name>` is the file's name in small letters, with a hyphen where there are spaces or signs. Bringing a save from elsewhere: [Saves](Saves.md#game-boy-color-and-advance).

## What isn't there

Rumble, the cartridges with a light, gyro or tilt sensor for the Advance (the Game Boy's tilt works), the Game Boy's printer and infrared port,
the Advance's wireless adapter, cheats, and mods. A game that says the emulator isn't supported may go on with **Advanced options, Simulate a real GBA**.
