# An icon in the HOME menu (Switch only), and `prod.keys`

> [!NOTE]
> **`prod.keys` is needed for this and for nothing else.** Playing, installing encrypted 3DS games, mods, updates and DLC
> never ask for it. If you don't want icons in the HOME menu, you don't need the file.
> This option is only on a Switch (the first one): a Switch 2 has no way to install such a title.

## What it does

*Install it in the HOME menu*, in a game's options (**X** on the game), makes a small title with the game's name and
picture and installs it on the card. Opening it starts Toronja Loader with that game and the console's full memory,
without holding R and without the Homebrew menu.

The title is only a shortcut: it has nothing of the game in it. Toronja Loader and the game's file must stay where they
are. The same option takes the icon away.

## What it needs

| | |
|---|---|
| Custom firmware (Atmosphère) with **signature patches** | The console doesn't start a homemade title without them |
| **`/switch/prod.keys`**, your own console's | A title's files have to be encrypted with the console's keys to be installed |

Two keys of the file are read to encrypt the title's files. Nothing of it is kept, copied or sent anywhere, and the
program has no keys of its own inside.

## Getting `prod.keys` from your console

It is made by **Lockpick_RCM**, a payload that reads the keys of the console it runs on:

1. Put `Lockpick_RCM.bin` in `/bootloader/payloads/` on the card.
2. Restart into Hekate, **Payloads**, `Lockpick_RCM.bin`.
3. Choose **Dump from SysNAND**. It writes `/switch/prod.keys` on the card.
4. Go back to Hekate and start the console as usual.

That is where Toronja Loader looks for it: there is nothing to copy. The file is your console's own: don't share it.

## If the console doesn't take the title

The `.nsp` that was made is left in `/3ds-nx/`, to install with another installer. If that one refuses it too, the
signature patches are missing or older than the console's firmware.

## Not tried yet

Installing an icon this way hasn't been run on a console yet: tell us how it goes.
