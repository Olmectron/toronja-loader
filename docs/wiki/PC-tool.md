# With the PC tool

Toronja Loader needs no PC. [3ds-nx](https://github.com/Olmectron/3ds-nx) is the project it comes from: a PC tool that
turns one game into a port of its own. Both keep their things in the same folders of the card (`/3ds-nx/...`), so the
tool can also do a few things for the games Toronja Loader plays. This page says which, briefly, and links to the
tool's own guides.

> [!NOTE]
> The tool finding the games that Toronja Loader plays on a card is new, and newer than the tool's last release.

## What the tool can do for your games

| What | In the tool | Its guide |
|---|---|---|
| **Screen layouts of your own**, drawn with the mouse and sent to the games on the card | Layouts | [Screen layouts](https://github.com/Olmectron/3ds-nx/blob/main/docs/layouts.md) |
| **Texture packs**: sent, and turned on and off for each game | Textures | [Mods and texture packs](https://github.com/Olmectron/3ds-nx/blob/main/docs/mods-and-textures.md) |
| **Mods and cheats** put on the card for a game | Console | The same |
| **Saves**: a slot backed up to the PC, restored, copied, deleted | Console | [Using the tool](https://github.com/Olmectron/3ds-nx/blob/main/docs/tool-guide.md) |
| **Shaders** made on the PC, and taken from one console to another | Shaders | [Sharing shaders](https://github.com/Olmectron/3ds-nx/blob/main/docs/shaders.md) |
| Sending files to the card by FTP or Toronja Transfer | Console | [Sending to the console](https://github.com/Olmectron/3ds-nx/blob/main/docs/sending.md) |
| A **port** of one game: its own NRO, with its shaders compiled and nothing to prepare on the console | Game | [Using the tool](https://github.com/Olmectron/3ds-nx/blob/main/docs/tool-guide.md) |

Everything the game shows while playing is in [On the console](https://github.com/Olmectron/3ds-nx/blob/main/docs/on-the-console.md),
and Toronja Loader's games have the same.

A layout can also be written by hand, with no tool: `/3ds-nx/games/<TITLE ID>/layouts.txt`
([the file](https://github.com/Olmectron/3ds-nx/blob/main/docs/layouts.md#the-file)).

## Shaders

A game draws with small programs for the GPU, "shaders", and each has to be compiled once for the console's GPU.

**With Toronja Loader the first time is heavier.** A port made on a PC carries every shader the tool could find in the
game's files, compiled. Toronja Loader starts a game with none:

- **Switch (deko3d):** the console compiles each one the first time it is needed: a short pause, once. The first minutes
  of a game have many.
- **Switch 2 (drako3d):** the same since the console got its own compiler (new, and tried with one game only so far): a
  shader is drawn through a general one for the moment it takes to compile, then kept.
- **OpenGL** (either console) compiles its own and keeps them, in `/3ds-nx/mesa_cache/`.

Every shader made is kept, so each pause happens once.

### Where they are

| Console | Every game's together | One game's, made on a PC |
|---|---|---|
| Switch (deko3d) | `/3ds-nx/dksh/pack.bin` and `pack.idx` | `/3ds-nx/cache/<TITLE ID>/shaders.bin` and `shaders.idx` |
| Switch 2 (drako3d) | `/3ds-nx/dksh2/pack.bin` and `pack.idx` | `/3ds-nx/cache/<TITLE ID>/shaders2.bin` and `shaders2.idx` |

### Taking them to another console

Copy `pack.bin` and `pack.idx`, both, from that folder of one card to the same folder of the other, with the game
closed. Only between consoles of the same kind: a Switch's are no use to a Switch 2, nor the other way.

If the other console has shaders of its own already, copying over them loses those. The tool's **Shaders** section
exports one game's and **adds** them to what the other console has:
[Sharing shaders](https://github.com/Olmectron/3ds-nx/blob/main/docs/shaders.md).

A port of the same game made with the tool, played on the same card, fills the same folders: Toronja Loader uses what it
left, and the other way round.

> [!IMPORTANT]
> Keep these files between your own consoles. A game's vertex shaders are translations of the game's own code.

### Making them on a PC

The tool's **Shaders** section, **Compile the new ones**, over the SD card or FTP: the shaders the game asked for on the
console and didn't have are fetched, compiled on the PC and sent back, ready for the next time the game is opened. Play a while, close the game, run it, and again after new places.

From the tool's folder, without the window:

    python tools/switch/dk_shaders.py sync --sd I:
    python tools/switch/dk_shaders.py --target switch2 sync --ftp <the console's address>:5000

**Before the game is ever played:** the tool reads a Toronja Loader game's file straight from the card, compiles every shader its
files show and puts them in the game's own pack in `/3ds-nx/cache/<TITLE ID>/`, adding to what was there. In the window: **SD games**,
the game, **Shaders**. Without the window:

    python tools/switch/card_games.py <the card> shaders <TITLE ID> switch
    python tools/switch/card_games.py <the card> shaders <TITLE ID> switch2

It is newer than the tool's last release.
