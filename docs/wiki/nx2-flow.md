# From nx2-flow

Copy `3ds-nx.ini` to `/nx2-flow/plugins/`, and the program to `/switch/toronja-loader/toronja-loader.nro` (or `/switch/toronja-loader.nro`). nx2-flow then has a "Nintendo 3DS
(Toronja Loader)" view, with each game's name, icon, 3D banner and jingle. nx2-flow 0.8.2 lists and starts them; the 3DS-size boxes for games with no
downloaded cover need a later one.

## What happens when a game starts

1. nx2-flow ends and starts Toronja Loader with the game's file.
2. If the game isn't prepared, **Toronja Loader** shows the bar while it does it. An encrypted one: [the installation, or the notice](Encrypted-games.md#from-nx2-flow).
3. Toronja Loader's start screen, unless it is turned off ("Toronja Loader's start screen", Off). **B** there goes back to nx2-flow.
4. The game.

## Going back

| From | It goes to |
|---|---|
| A notice, the game's options, the start screen | Straight back to nx2-flow |
| The game on a Switch 2 with drako3d (the default renderer): "Close game" in its menu, or + and − held | Straight back to nx2-flow |
| The game with another renderer, or on a Switch 1 | The HOME menu. The next time homebrew is opened, nx2-flow opens by itself, once |
| The game closed from the HOME menu | The same |

The last two need nx2-flow's stand-in for the Homebrew menu (`/nx2-flow/hbmenu.nro`). If something of the game can't be given back, it also goes to HOME
instead, and the game's log says why.

A game chosen in Toronja Loader's own list goes back to that list the same way (Switch 2, drako3d), **not tried on a console yet**.

`/3ds-nx/direct-return.txt` with `0` in it always goes to HOME. With `1` a Switch 1 goes straight back too, but **leave it off there**: in a test, the console
stopped answering at the second game and had to be turned off with its button held.

## The options

Every setting of Toronja Loader's start screen, and those of its menu's Advanced page, are in the game's settings in nx2-flow: resolution in handheld and docked, layout,
renderer, dynamic resolution, FSR, made frames, language, save slot, cheats, loading speed and the rest.

- **Program's own**: what Toronja Loader has saved for the game.
- Anything else goes over it **every time** the game is started from nx2-flow, and isn't saved in Toronja Loader: back to "Program's own", and the game has
  what it had.

A setting changed inside Toronja Loader comes back at the next start if nx2-flow has a value for it: set it to "Program's own" to leave it to 3ds-nx.

## Which folders it lists

The same as Toronja Loader, with those in `/3ds-nx/folders.txt`. A folder added only in nx2-flow works too: Toronja Loader adds it to its own when a game of it starts.
