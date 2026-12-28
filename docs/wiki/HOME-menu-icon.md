# An icon in the HOME menu (Switch only), and `prod.keys`

> [!NOTE]
> **`prod.keys` is needed for this and for nothing else.** Playing, installing encrypted 3DS games, mods, updates and DLC
> never ask for it. If you don't want icons in the HOME menu, you don't need the file.
> This option is only on a Switch (the first one): a Switch 2 has no way to install such a title.

## What it does

*Install it in the HOME menu*, in a game's options (**X** on the game), makes a small title with the game's name and
picture and installs it on the card. It is there for the 3DS's games, the DS's, and the Game Boy, Color and Advance's. Opening it starts
Toronja Loader with that game and the console's full memory, without holding R and without the Homebrew menu.

The title is only a shortcut: it has nothing of the game in it, it doesn't ask who plays, and it keeps no save data of its own (a game's saves are
where they were, on the card). Toronja Loader and the game's file must stay where they
are, with the same name. The same option takes the icon away.

## Its picture

The pictures there are of the game are shown together, and you choose one with **A**:

| | |
|---|---|
| 3DS and DS | The game's own icon, there from the first moment. With internet, its **covers** from [GameTDB](https://www.gametdb.com): one for each language there is, its box and its cartridge |
| Game Boy, Color and Advance | Their files have no icon. With internet, its **covers** and its title screen, from the [libretro-thumbnails](https://github.com/libretro-thumbnails) collection. And from the game itself: the program lets it begin on its own, for some seconds, and takes its title screen and other pictures of how it begins. Then the last thing you saw of it, those of its saved states, and its name in letters |
| All of them | **Yours**: PNG, JPEG or BMP files in `/3ds-nx/icons`, of any size. One called as the game, or as its file, is the first |

Covers and pictures join the others as they come: you can choose before they are all there. With no internet, nothing is waited for.

The game that begins by itself has no save: yours isn't read or written.

> [!NOTE]
> The covers are asked for by the four letters of the game's code, or by the name of its release. Nothing else is sent. With the console off the
> net (airplane mode), or with **Covers from the internet** off in the list's settings (**Y**), nothing is asked for.

Then you see the icon as the HOME menu will have it:

| | |
|---|---|
| **X** | Changes the name it will have there, with the console's keyboard |
| **Y** | A picture that isn't square is put whole, over itself out of focus. This makes it fill the icon instead, its sides cut |
| **A** | Installs it |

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

## Playing with other consoles from an icon

By **local wireless (LDN)** a console only finds those that opened the program the same way: all from an icon, or all from the Homebrew menu
over the same Switch game. From icons, a 3DS game finds the same 3DS game's icon; the DS's and the Game Boys' find one another whatever their
files are called. **Local network** doesn't mind how each was opened.

## If the console doesn't take the title

The `.nsp` that was made is left in `/3ds-nx/`, to install with another installer. If that one refuses it too, the
signature patches are missing or older than the console's firmware.
