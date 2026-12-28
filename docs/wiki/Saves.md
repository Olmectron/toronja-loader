# Saves

Where each game's save is, how to keep a copy, and how to bring one from another console or program.

> Close the game before touching its save: a running game writes it again.

## Where they are

| Games | On the card | What it is |
|---|---|---|
| 3DS | `/3ds-nx/saves/<TITLE ID>/` | Folders with the game's own files: `savedata/`, and `extdata/` for the games that have it |
| DS, DSi | `/3ds-nx/saves/ds/<name>.sav` | One file, as a flash card's |
| Game Boy Advance | `/3ds-nx/saves/gba/<name>.sav` | One file, as other programs have it |
| Game Boy, Game Boy Color | `/3ds-nx/saves/gb/<name>.sav` | The same |

On Windows they are in the `3ds-nx` folder beside the program, called the same: a save goes from a console to the PC and back by copying it.

- `<TITLE ID>` is the game's 16 digits (`00040000...`), the same with its update or without it.
- `<name>` is the game's file name in small letters, with one hyphen where there are spaces or signs. If you rename the game's file, rename its save too.

  | File | Save | |
  |---|---|---|
  | `My Game - Part 2 (USA).nds` | `my-game-part-2.sav` | **DS**: what is in parentheses or brackets is left out, and 32 letters at the most |
  | `My Game - Part 2 (USA).gba` | `my-game-part-2-usa.sav` | **Game Boys**: all of the name, 80 letters at the most |

The easy way to know the right one: open the game once, save in it, close it, and look for the newest file or folder.

## Keeping a copy

Copy **`/3ds-nx/saves`** whole: it has every console's. The Game Boys' saved states are apart, in `/3ds-nx/gba/<name>/`.

For a 3DS game copy its **empty folders** too: some games call a save corrupt when one is missing.

## More than one save

| | |
|---|---|
| **3DS: nine slots** | Chosen in the screen before the game or in its menu. Slot 1 is the folder itself, the others are `slot2/` to `slot9/` inside it, each with its own `savedata/` |
| **Game Boys: saved states** | In the game's menu, **Saved states**. They are of this program only: keep the game's own save too |
| **Several players at one console** | `<name>.p2.sav`, `.p3.sav` and `.p4.sav`, beside player 1's: [Several players at one console](One-console.md#saves) |

## Bringing one from elsewhere

Keep a copy of both saves first. The game has to be of the **same region**. Saved states of other programs can't be used: save inside the game there.

### Game Boy, Color and Advance

Copy the `.sav` with the name above. Or leave it beside the game, called as it (`My Game (USA).gba` and `My Game (USA).sav`): the first time, when the game has no save here,
that one is taken.

### DS

Copy the `.sav` with the name above. The one of a flash card or of most emulators is right as it is; with another ending, export it there as a "raw" `.sav` first.
The first time a save is opened, a copy of it stays beside it as `<name>.sav.before`.

### 3DS

1. Open the game once here, until it can save, and close it: that makes its folders.
2. Get the save as **files**, not as one:
   - From a 3DS: a copy made with a save manager such as Checkpoint. It is a folder in the 3DS's card.
   - From another program that keeps saves as files: the game's `data/00000001` folder.
3. Copy **what is inside** that folder, with its empty folders, to `/3ds-nx/saves/<TITLE ID>/savedata/`, in place of what is there.
4. If the game has extra data (**extdata**) and you have a copy of it, it goes inside the folder with 16 digits that is in `/3ds-nx/saves/<TITLE ID>/extdata/`.

To take it back to a 3DS, the same files go in the save manager's folder, and it restores them. A save made with a newer update may not open without it, as on a 3DS.

The [PC tool](PC-tool.md) copies, restores and deletes the slots of 3DS games over the network.

## If the game doesn't find it

| Look at | |
|---|---|
| The name | It is the commonest one: small letters and hyphens, and on a DS nothing in parentheses. For a 3DS game, the title id is the **game's**, not its update's |
| The place | 3DS: the files right inside `savedata/`, not in another folder there. DS and Game Boys: the folder of that console |
| The slot | 3DS: the one chosen in the screen before the game |
| The region | A save of another region isn't the same game's |
| **The log** | A 3DS game's says which slot was opened, and its folder: [where it is](Problems.md#the-logs) |
