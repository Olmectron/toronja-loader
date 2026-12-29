# DS games

`.nds` files are in the same list as the 3DS's games, each marked **DS**, with the icon and name in its banner.

> **Still in development.** Some games may not start, or may have faults in picture, sound or speed. Keep a copy of your saves.

## Where they go

In any folder where [3DS games are looked for](Files-and-folders.md) (`/3ds-nx/roms` is the usual one), or in `/roms/nds`,
`/roms/ds`, `/nds` or `/roms`. They start at once: nothing is prepared or copied, and no file of a DS or a 3DS is needed. (One that is
[encrypted as its card is](Encrypted-games.md#ds-and-dsi-games) needs one.)

## Playing

| Button | |
|---|---|
| A, B, X, Y, L, R, the D-pad or the left stick | The DS's |
| + / − | START / SELECT |
| The touch screen | The bottom screen, wherever the layout puts it |
| Right stick pressed | The next screen layout, of those marked in the menu (**Screens**) |
| Left stick pressed | A pointer for the bottom screen: the right stick moves it, ZR touches |
| **+ and − together** | The menu, the same as over a 3DS game: the 3D's resolution, the picture sent to the TV, the screens, the game's language, the DS's lid, local play. Held for 6 seconds: closes the game |

Closing the game goes back to the list, or to the HOME menu after some games. More about the buttons: [Controls](Controls.md); about where the screens go: [Screen layouts](Screen-layouts.md).

The game is told the console's own date and time, and its language, which the menu can change (**General, Game language**) for the game's next start. A DS has six
languages (Japanese, English, French, German, Italian and Spanish): with a console in another one, the game is told English. A game that isn't in the language it is told
chooses its own, as on a DS: most often English.

On a Switch (the first one), **X** on a game in the list also puts [its icon in the HOME menu](HOME-menu-icon.md).

## Playing with others

A game's own local multiplayer (DS Wireless Play) works between consoles, each with its copy of the game, as if the DSs were near: start it in each one from the
game's menus. How they meet, what they need and what to look at if they don't: **[Playing with others](Multiplayer.md)**.

**Two players at one console** have a DS each in it, with a controller, two screens and a save of their own: the menu's **Multiplayer**, **Players at this console**.
[How it goes](Multiplayer.md#two-players-at-one-console).

Another console can also show this one's game and play it, with [Toronja Link](Toronja-Link.md).

## DSi games

Games made only for the DSi, those of its shop (DSiWare), start too. This part is new, so expect more faults than with a DS's.

- They come as `.nds` files, or inside a `.cia` of the 3DS's shop, which [the program takes them out of](Encrypted-games.md#game-boy-advance-and-dsi-games-from-the-3dss-shop).
- As the shop gives them, the start of their program is encrypted: [one file from your own 3DS, DS or DSi](Encrypted-games.md#ds-and-dsi-games) opens them all.
- Nothing else of a DSi is needed. Some of them write with the letters the console keeps, which are Nintendo's and aren't here: an open font takes their place, so the letters look
  different and a text may not fit as it did.
- Their save is `<name>.sav`, and `<name>.sav.private` beside it for the ones that have a second.
- A game that goes back to the DSi's own menu goes back to the list.
- There is no camera, no SD card and no internet inside them.
- A copy made with a tool that erases the DSi's part of the file can't start, and the program says so: make the copy again from the original.

Games for both consoles, DS and DSi, play as on a DS.

## The picture

In the menu, **Graphics** ([all of it](Graphics.md)):

- **Resolution**: the 3D's, up to 6 times a DS's.
- **Picture filter**: how the pixels are drawn: sharp, smooth, or like another screen (a tube television, a portable's LCD, a dot matrix, a painting...).
  More can be added: each is a small text file in `/3ds-nx/filters`, where a `readme.txt` says how they are written.
  On a Switch the row says which are heavy, and how much of the graphics chip's time the chosen one takes now.
- **Aspect ratio (top)** and **Aspect ratio (bottom)**, one for each screen: 4:3, as a DS's, or 16:9 where the layout has room beside it (**Top only** and **Bottom
  only** leave the most). For a game that is played on the bottom screen, that one alone is enough.
  - **16:9, wider view (3D)** (an experiment): 3D scenes go on past the DS's edges. What the game leaves out because a DS wouldn't show it can be missing there.
  - **16:9, wider view (3D and flat)** (an experiment): 2D scenes too. What a flat game showed before is remembered and stays around the screen; what it
    hasn't shown yet is black or dim, and the characters out there aren't seen until they come in.
  - **16:9, stretched**: the same picture, wider.

## Its files

| | |
|---|---|
| `/3ds-nx/saves/ds/<name>.sav` | The save, as a flash card's: copy one from elsewhere there, with that name. The first time, a copy of it stays beside it as `.before` |
| `/3ds-nx/saves/ds/<name>.p2.sav` | Player 2's save, with two players at the console |
| `/3ds-nx/games/<name>/options.txt` | What was chosen in its menu |
| `/3ds-nx/games/<name>/layouts.txt` | This game's own screen layouts, made in its menu, with the PC tool or by hand ([layouts](Screen-layouts.md)) |
| `/3ds-nx/layouts/ds.txt` | Your layouts for every DS game |
| `/3ds-nx/games/<name>/log.txt` | What happened the last time, to send with a report |

`<name>` is the file's name in small letters, with what is in parentheses left out and hyphens for the spaces. Bringing a save from elsewhere: [Saves](Saves.md#ds).

## What isn't there

Online play (Nintendo WFC), Download Play, the DSi's cameras, mods, cheats and save slots: those of the [Features](Features.md) page are the 3DS's.
