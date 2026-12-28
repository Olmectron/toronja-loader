# The game on another console, with Toronja Link

**Toronja Link** ([source](https://github.com/Olmectron/toronja/tree/link-touch/tools/gameshare/receiver-nx)) is a small program for another Switch, in the same zip as Toronja Loader. That console shows the game that this one is playing, with its
sound, and plays it with its own buttons, sticks and touch screen: from another room, or with the bottom screen in the hands while the top one is on the television.

For **3DS and DS games**. Nothing of the game is needed on the other console.

> There is **one** game, on one console, and both consoles' controls drive it. For each one with a whole game of their own, it is
> [playing with others](Multiplayer.md).

## Step by step

1. **On the console with the game**, open the game's menu (**+ and −**), **Multiplayer**, **Share screens**, and choose how:

   | | |
   |---|---|
   | **Wi-Fi network** | Both consoles in the same router |
   | **Local wireless** | From console to console, with no router |

2. **On the other one**, open Toronja Link (`toronja-link.nro`: it comes in the same zip, in `/switch`) and choose the same. It finds the game by itself.
3. The first console's menu says **(connected)**, and the picture is on the other one.

To end it, **Share screens** back to **Off**, or close Toronja Link. It is off again each time a game starts.

## What goes and what comes

| To the other console | From it |
|---|---|
| The top screen, the bottom one or both, as chosen in Toronja Link | Its buttons and sticks, together with this console's |
| The sound, if it is on in Toronja Link | Its touch screen |
| | Its motion and an amiibo read there, for the 3DS games that use them |

The screens go at their own size, whatever the resolution of the picture here, and arrive some moments later than here: more so on a busy network. For quick games, look at the
console that has the game.

## Which console can be the other one

| | |
|---|---|
| **Wi-Fi network** | A Switch or a Switch 2, each with the Toronja Link of its own zip |
| **Local wireless** | A Switch, with the Homebrew menu open the same way on both: over the same Switch game |

The console **with the game** can be either.

## While playing with others

The console has one wireless, for one thing at a time. While the game plays with others by **local wireless (LDN)**, share its screens by **Wi-Fi network**; while it
is shared by **Local wireless**, its local play can't use it, and the console is off its Wi-Fi.

## If they don't find each other

| Look at | |
|---|---|
| The way | The same on both |
| Wi-Fi network | The same router, not its guest network. Some routers keep their devices apart: try **Local wireless** |
| Local wireless | The Homebrew menu over the same Switch game on both, and airplane mode off |
| **(couldn't start)** in the menu | The wireless is in use by the game's local play, or the console is in airplane mode |
| It goes, but in jumps | The network: nearer the router, on 5 GHz, or the other way |

## Where it isn't

Game Boy games, and the [Windows program](Windows.md).
