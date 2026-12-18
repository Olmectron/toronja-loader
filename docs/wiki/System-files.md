# 3DS system files

Some games read files that are in the 3DS, not in the game: without them, they stop as they start or at some screen.

| Title id | What it is |
|---|---|
| `0004009b00014002` | The **shared font**: many games write all their text with it |
| `0004009b00010202` | The **Mii data** |
| `000400db00010302` | The bad-word list |
| `0004009b00010402` and others | The list of regions, other regions' fonts |

## Putting them on the card

The [GodMode9 script](Encrypted-games.md#the-files-from-your-3ds) copies them too. Without it: in GodMode9 open `[1:] SYSNAND CTRNAND`, `title`, and copy
the folders `0004009b` and `000400db` to any of these on the Switch's card:

`/3ds-nx/system_archives/`  ·  `/3ds-nx/`  ·  `/3ds-nx/keys/`  ·  `/gm9/out/3ds-nx/`  ·  `/gm9/out/`

The next time the list is opened they are found and kept as `/3ds-nx/system_archives/<title id>.romfs`, one set for every game. A `.romfs` made by the
PC tool goes there as it is. The copied folders can then be deleted.

They may need `boot9.bin` in `/3ds-nx/keys`, as they come encrypted from some consoles.

## Without them: open stand-ins

Toronja Loader carries open stand-ins for four of them (the shared font, the Mii data, the list of countries and the bad-word list: the ones
the Citra emulator uses, none of them Nintendo's) and writes them to `/3ds-nx/system_archives/open`. A game gets one only while
your 3DS's own file isn't in `/3ds-nx/system_archives`, so a game that needs the font or the Mii data starts either way. With the
stand-ins the text has another typeface and Miis may look plainer or wrong: your 3DS's own files are the ones that show a game as it is.

The list says at the bottom when the font or the Mii data of your 3DS is missing. A game that asks for another archive that isn't
on the card says which one in its error.
