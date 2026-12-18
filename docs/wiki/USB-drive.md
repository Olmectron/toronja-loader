# USB drive

> [!CAUTION]
> New, and **not tried on a console with a drive yet** in this program (2026-12-17). The part that reads the drive is nx2-flow's.

FAT32 and exFAT drives, with or without a partition table. The drive is **only read**: nothing is ever written to it, and it needs no safe removal.

## Using one

In the list: **−  Folders**, **USB drive**. Choose a game, or press **Y** in a folder to have its games always listed. That folder is kept in
`/3ds-nx/folders.txt` as `usb:/...`, and from then on the drive is read when the list opens. While no folder of a drive is named, no drive is touched.

A game file cut in parts for a FAT32 drive is listed as one: `Game.3ds.001`, `Game.3ds.002`..., or a folder `Game.3ds` with `00`, `01`... in it.

What is written goes to the card as always: the prepared code, saves, and the decrypted copy of an encrypted game.

## While playing

Leave the drive in. If it is taken out, or the console sleeps and the drive lets go, the game waits and says so on the screen; it goes on when **the
same drive** is back. Closing the game from its menu works while it waits.

## What keeps the console safe

- The drive is taken only when you ask for something of it, and let go before the program ends, so that the next one finds it free.
- The speed of a read is measured first, and the size of reads known to work is used if a larger one fails.
- "In use by another program": the console gives one program at a time the USB. Close this one from HOME and open it again; if that isn't enough,
  restart the console.

## From nx2-flow

Turn the USB drive on in its settings, and name a folder of the drive (here with **Y**, or in the view's folders there). Its games are listed and started
like the card's. nx2-flow lets go of the drive before starting the game.
