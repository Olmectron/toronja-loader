# On Windows

> [!WARNING]
> **Experimental.** The Windows program is much newer than the consoles' and has been used far less: expect games that fail, look wrong or run slowly.
> Keep a copy of your saves. The Switch and the Switch 2 are still what Toronja Loader is made for.

The same list, the same menus and the same way of running **3DS** and **DS** games, in a window. The Game Boys' games are only in the consoles'
program for now ([what isn't there](#what-isnt-there)).

## What it needs

| | |
|---|---|
| Windows | 10 or 11, 64 bits |
| Processor | One with SSE4.2 (made after 2009 or so). The faster each core, the better |
| Graphics | OpenGL 4.3, with the driver of the card's maker. Without it a 3DS game is drawn by the processor, slowly |
| Room | A few MB for each game, beside the game's own file |

## Begin

1. Take everything out of the `.zip` to **a folder of its own** that you can write in: `Documents\Toronja Loader`, for example, not `Program Files`. Saves and settings
   are kept beside the program, in its `3ds-nx` folder.
2. Open `toronja-loader.exe`. The program isn't signed, so Windows may say that it protected your PC: **More info**, **Run anyway**.
3. Press **−** and choose the folder where your games are. `.3ds`, `.cci`, `.cxi`, `.cia` (with their updates and DLC) and `.nds` files are found in it, three folders
   deep. `3ds-nx\roms`, beside the program, is looked in too.
4. Choose a game with the arrows and **Enter**, or with the mouse. A game's file dropped on `toronja-loader.exe` starts at once.

Nothing is installed: to take the program away, delete its folder (your saves are in it).

## Keys

**In the list and the menus**, a key does what the button with its name does:

| Key | |
|---|---|
| Arrows, **Page Up**, **Page Down** | Move |
| **Enter** or **A** | Choose |
| **Escape**, **Backspace** or **B** | Back |
| **X**, **Y**, **+**, **−** | The buttons with those names |
| **V** | Another way to show the list |
| Mouse | Everything can be clicked |

**In a game:**

| Key | 3DS, DS |
|---|---|
| **A**, **S**, **Z**, **X** | A, B, X, Y |
| **Q**, **W** | L, R |
| **1**, **2** | ZL, ZR (3DS) |
| Arrows | The Circle Pad; a DS's D-pad |
| **T**, **G**, **F**, **H** | The D-pad: up, down, left, right |
| **I**, **K**, **J**, **L** | The C-stick |
| **Enter**, **Backspace** | START, SELECT |
| Mouse | The touch screen |
| **Tab** | The next [screen layout](Screen-layouts.md) |
| **U** | Stands the console up, for a game that looks at how it is held, and lays it down again |
| **Escape** | The menu |
| **F11**, or **Alt** and **Enter** | The whole screen |

To change them, edit `keys.txt`, which the program writes beside itself the first time a game or the list reads the keyboard: one `button = key` a line.

**A controller** that Windows takes as an Xbox one works too, by the place of its buttons and not their letters: the one on the right is A. Its two middle buttons
together open the menu.

## The menu

It is the consoles' one, with what makes sense here: resolution, FSR 1, [filters](Graphics.md#picture-filters), frames in between,
[layouts](Screen-layouts.md) (their editor takes the mouse), cheats, buttons. [Mods, texture packs and cheats](Mods.md) go in the same folders, inside the `3ds-nx` that is
beside the program: where the wiki says `/3ds-nx/` on the card, it is that one. A card's `3ds-nx` folder can be copied here, or this one to a card: saves and settings are the same.

## Playing with others

**DS games**, with other PCs, a Switch or a Switch 2 in the **same network**: on the consoles, choose **Local network** in the menu's **Multiplayer, Local play**. All of them
need the same version of Toronja Loader and the game's file. The first time, Windows asks whether the program may use the network: it has to be allowed in private ones.
[Playing with others](Multiplayer.md#ds-games)

**Two players at this PC**, for DS games too: the menu's **Multiplayer**, **Players at this PC**. Each has a DS, with its own screens and save, as
[on a console](Multiplayer.md#two-players-at-one-console).

- Player 1 has the keyboard and the mouse, and player 2 the controller. With two controllers, the first is player 1's too.
- Without a controller, player 2 can have keys: add them to `keys.txt` with `p2_` before the button (`p2_a = num5`, `p2_up = num8`), and open the game again.

3DS games can't play with others from a PC yet.

## What isn't there

- Game Boy, Game Boy Color and Game Boy Advance games.
- The 3DS's local play, sharing the screens with Toronja Link, and local wireless (LDN), which is the consoles' own.
- Motion (other than the **U** key), amiibo, icons in the HOME menu, and nx2-flow.
- Linux: not yet.

## If something fails

| | |
|---|---|
| "Nothing can be written in its folder" | It is in a folder of the system's: move it to one of yours |
| "This program is in Windows' temporary folder" | It was opened from inside the `.zip`: take it out first |
| "This PC's graphics driver has no OpenGL 4.3" | Install the driver from the graphics card's maker (Windows' own, or a remote desktop, may not have it) |
| Short pauses the first times | Shaders being made. They are kept |
| No sound | The game goes on in silence when Windows' sound output doesn't answer: check it, and start the game again |
| A game closes or looks wrong | Its log is `3ds-nx\saves\<title id>\log.txt` for a 3DS game, `3ds-nx\games\<name>\log.txt` for a DS one. Say in the report that it is the Windows program |

The rest is as on the consoles: [Problems](Problems.md).
