# Updates and DLC

**No structure is needed.** Copy them as they are, `.cia`, to any of [the folders](Files-and-folders.md). There is nothing to install,
no folder to make for each game and no name to give them: what a file is, and which game it belongs to, is read from inside it.

## What is recognised

| | |
|---|---|
| The file | A `.cia`, as GodMode9 or another dumper makes it. An update or DLC taken apart into folders is not taken |
| Where | Any folder that games are looked for in, up to three folders deep. It may be a different folder from its game's, or a USB drive |
| Its name | Any |
| Its region | The same as the game's: see below |
| Encrypted or not | Both. An encrypted one is [installed](Encrypted-games.md) with its game |
| How many | Any. The newest update is used, and every DLC file of the newest version |

For example, all of these work together:

```
/3ds-nx/roms/My game.3ds
/3ds-nx/roms/My game update.cia
/3ds-nx/roms/dlc/anything.cia
```

The list shows what it found under the game's name: `update 1.2.0, DLC`. If it doesn't, see [how they are matched](#how-they-are-matched).

## How they are matched

Every 3DS title has a number of 16 digits, its title id. The first half says what it is, the second which game it belongs to:

| First half | What it is |
|---|---|
| `00040000` | A game |
| `00040002` | A demo |
| `0004000e` | An update |
| `0004008c` | Add-on content (DLC) |

An update or DLC belongs to the game **with the same second half**. So:

- The **region** has to be the same: a European update doesn't go with an American game, as their numbers differ. It isn't used, and the
  list doesn't show it under the game.
- The file's name doesn't matter. The number is read from inside.
- An update alone, without its game, isn't listed.

## Which one is used, if there are several

- **Updates:** the one with the highest version. Of two copies of it, the decrypted one.
- **DLC:** the newest version, and every file of it: some games' content comes in several `.cia` files.
- **The game:** the decrypted copy before an encrypted one.

The list says it under the game's name: `update 1.2.0, DLC`.

## What each does

- **An update** changes the game's program (so the game is prepared again) and lays its files over the game's.
- **DLC** is read by the game as if it were installed. It changes no code: nothing is prepared again. Only the contents in the file are
  there: a `.cia` made from a 3DS has those that were bought and downloaded on it.

Turn either off in the game's options: **X** in the list, or the game's settings in nx2-flow.

Saves are the same with an update or without it. Some games don't open a save made by a newer version, as on a 3DS: keep a copy.

## Making the `.cia` on your 3DS

GodMode9: HOME, `Title manager`, `[A:] SD CARD`, choose the title, `Manage Title...`, `Build CIA (standard)` for a decrypted one that needs nothing
else here. The files are in `0:/gm9/out`.
