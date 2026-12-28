# A Game Boy Advance on a GameCube, with Cachalote

Some GameCube games use a Game Boy Advance as a controller: plugged with its cable, it shows a map, a menu or each player's own screen. Two programs do that
between consoles:

- **Cachalote**, Toronja Loader's sister for GameCube and Wii games, runs the GameCube's game on one console.
- **Toronja Loader** is the Game Boy Advance, on another console for each player, up to four.

> **Still in development.** Cachalote is a program of its own, with its own releases. It isn't part of Toronja Loader, and Toronja Loader needs nothing of it for
> its own games.

## What you need

| Console | Program | Files |
|---|---|---|
| One, with the television | Cachalote | The GameCube's game |
| One more for each Advance | Toronja Loader | None for most games. For a few, the Advance's own game (`.gba`) |

## Step by step

**1. On the console with the GameCube's game**, in Cachalote, with the game running, open its menu:

- **Controls**: the player who will have the Advance, **Game Boy Advance, another console**.
- **Multiplayer, Game Boy Advances**: how they come, **Local wireless (LDN)** or **Local network**.

**2. On each other console**, in Toronja Loader:

- With **no cartridge**, which is what most games ask for: in the games' list, **ZR** until **Game Boy**, and the first one: **Game Boy Advance with no cartridge**. The screen says
  that it waits for a program, and how.
- With **an Advance game** that is linked to the GameCube's: start it and choose its link option, as with the real cable. It joins by itself.

**3. In the GameCube's game**, go where it asks for the Advance. It sends its program by the cable, that begins on the Advance's screen, and that console's buttons play
it.

## How they meet

As in [all the rest](Multiplayer.md#how-the-consoles-meet), both sides need the same choice:

| | Cachalote | Toronja Loader |
|---|---|---|
| Local wireless (LDN) | **Multiplayer, Game Boy Advances** | The menu (**+ and −**), **Multiplayer, Local play** |
| Local network | The same row | The same row |

- By **local wireless**, the Homebrew menu has to be open over the **same Switch game** on every console.
- An Advance with no cartridge goes by itself to the GameCube's port that asks for one. If it doesn't, **Multiplayer, Look for rooms** shows it as **GameCube**.
- One player for each console: a console with several players in its own screen can't be plugged there.
- If the connection is cut, the Advance goes back in by itself when the consoles see each other again.
- While plugged there are no saved states and no fast forward.
- The cartridge's file goes by itself, once, to the console with the GameCube's game if it hasn't got it.

## All in one console

Cachalote can also have the Advances **built in**: a player's controller is **Game Boy Advance, built in**, and its screen goes beside the game's. Then Toronja
Loader isn't needed. The Advance's code in both programs is the same.

## If it doesn't connect

| Look at | |
|---|---|
| Both programs' versions | The Advance's side has to be of the same time in both: update the two together |
| The way | The same on both sides, local wireless or local network |
| The port | In Cachalote, **Controls**: that player has to be **Game Boy Advance, another console** |
| The game | It has to be asking for the Advance: many only look for it at one moment |
