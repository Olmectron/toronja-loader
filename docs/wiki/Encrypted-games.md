# Encrypted games

A game in **yellow** is encrypted. To play it, a decrypted copy is made once ("installing"), which needs some files from your own 3DS.

> [!NOTE]
> If your files are decrypted already, none of this is needed.

## The files from your 3DS

1. Copy `/3ds-nx/3ds-nx-keys.gm9` from the Switch's card (the program writes it there when it is needed) to `/gm9/scripts/` on the 3DS's card.
2. On the 3DS, open GodMode9 (hold START while turning it on), HOME, `Scripts`, `3ds-nx-keys`. It only reads the console.
3. Copy the `3ds-nx` folder it makes to the root of the Switch's card.

| File in `/3ds-nx/keys` | What for |
|---|---|
| `boot9.bin` | Always needed |
| `GodMode9.firm`, or `arm9.mem` and `aeskeydb.bin` | Needed by `.cia` files and by games from 2013 on |
| `seeddb.bin` | Games bought from the eShop from 2015 on, most of them: each has a "seed" of its own |
| `<title id>.dat` | One game's seed alone (16 bytes), instead |

The files' names don't matter, except a `.dat`'s: each key is known by what it is. They are from **your** console: don't share them. The
program has none of them inside.

`seeddb.bin` has the seeds of the games **installed on that 3DS**. A game that asks for its seed wasn't on it.

## Installing

**A** on a yellow game says what will be copied and how much it takes. Then:

| | |
|---|---|
| **A** | Decrypt, and delete the encrypted files when the copies are made and checked |
| **X** | Decrypt and keep the encrypted files (the game's options can delete them later) |
| **B** | Back |

- Each decrypted copy is made **in the same folder as its original**, the game, its update and its DLC. One from a USB drive goes to
  `/3ds-nx/games/<title id>/` on the card.
- Each is checked against the hashes in the file. If one doesn't match, it is said, and nothing is deleted: the original may be damaged.
- The card needs room for both until the copies are done.

On a **Switch 1**, **Y** does as A and also puts an icon for the game in the HOME menu. That needs `/switch/prod.keys` (Lockpick_RCM) and the
signature patches any homemade icon needs.

A 3.7 GB game takes a few minutes.

### Only one part

What is encrypted is seen part by part: the game, its update, its DLC. The game's options (**X** on the game) have a row for each
encrypted one, **Decrypt only the game**, **only its update**, **only its DLC**, and one for all of them when there are several.
The update's and the DLC's rows say `(encrypted)` beside their names.

A game that can be read, with an update or DLC that is encrypted, isn't yellow. Starting it asks what to do: **A** decrypts
that part, **X** plays without it (it is turned off in the game's options, where it can be turned on again).

## From nx2-flow

Choosing an encrypted game there opens the same screen. If the files from your 3DS aren't on the card, a notice says what is missing, and
**any button goes back to nx2-flow**.
