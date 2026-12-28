# Game Boy, Color and Advance

The games of these three consoles in Toronja Loader. The code of the one chosen is translated to the console's own (AArch64) before it starts.

It shares nothing with the 3DS's and DS's runtimes: `build_switch.py --universal` links it as one object with only `gba_play` in sight
(`gba_part`; its files are in `tools/switch/gba_files.py`), and `port/switch/frontend_switch.cpp` calls that with the file its list gives.
Which files are listed is `port/direct/gb.cpp`'s; `.7z` and `.zip` files are read by `archive.cpp` (LZMA, LZMA2, deflate). For who plays:
[the wiki's page](../../docs/wiki/GBA-games.md).

A second symbol, `gba_opening` (`opening.cpp`; a third beside it, `gba_archive`, says which game an archive has), is the list's: a game run for some seconds with no save, sound or files, for the pictures of its icon in
the HOME menu.

Everything it writes is in `3ds-nx/saves/gba`,
`3ds-nx/saves/gb` (plain `.sav` files; one found beside the game is taken the first time) and `3ds-nx/gba/<game>` (states, the log, what was learned
of its code). The picture is drawn with the display's own pixels: a television's, up to
1080 lines on a Switch and 2160 on a Switch 2, or the console's own screen's. No BIOS is needed: `gba_bios.cpp` does its calls.

With `none` in place of a file it is an Advance with no cartridge, which waits for a program by the cable. In a game:

| Button | |
|---|---|
| A, B, L, R, +, - | A, B, L, R, START, SELECT |
| X, Y | A and B, pressed again and again |
| ZR, ZL | fast forward: while held, or until pressed again |
| left stick pressed in, and ZR or ZL | save a state, or load it |
| + and - together | the menu |

All of them can be changed in the menu, **Controls**: one button, several held together, or more than one way to do the same (`3ds-nx/gba/keys.txt`).
A button that is also part of a combination waits three frames for the others.

The menu is laid out as the 3DS's and the DS's (`port/switch/frontend_switch.cpp`, `port/ds/switch/overlay.cpp`): the same sections in the same order, and an option that
another of them has goes by the same name, with the same values, in the same section. Only its own: **Saved states**, and the rows the others have nothing like.

## The picture

**Screen size.** As large as fits; whole multiples of its pixels (pixel perfect), with a border or with the edges cut; the whole screen, cut or stretched;
4:3; two, three or four of the screen's pixels each.

**Picture filter.** Three plain ones and eleven more, each a small `.glsl` file: smooth edges, CRT television, scanlines, a portable's LCD, dot matrix, in the shade, in the sun, old
TV cable, glow, painting, toy bricks. They are the program's, for every console's games (`port/filters`), and any other copied to `3ds-nx/filters` is in the menu:
the console compiles it the first time it is chosen. How to write one: the `readme.txt` in that folder.

**Picture around it.** One of the player's, from `3ds-nx/layouts/pictures`; the game goes in its largest hole, and several players' in several holes if there are as many
of about the same size (`port/switch/picture.cpp`).

**Aspect ratio, 16:9 with a wider view (an experiment).** More of the game than its screen shows, up to 640x360. The console's memory holds little more than what is seen, so
the places the camera has been through are remembered and drawn around the picture (`wide.h` says how, and what it can't know: what hasn't been seen is
black, and things that move are only there at the screen's edge). It does nothing to the game itself.

## The link cable

It connects by itself: when a game looks for others at its port (its link mode, its trading room), the consoles that run the same game and do so too are
linked, with nothing to choose. Each goes on as it was, nothing begins again. A console alone waits and goes on playing meanwhile.

By which way they meet is each game's own choice, in the menu under **Multiplayer** > **Local play** (kept as `3ds-nx/gba/<game>/local_play.txt`), and for some seconds the screen says which it is when the
game begins to look. Two consoles that have chosen different ones never find each other, for only the chosen one is used:

- **Local wireless (LDN)**, unless it is changed: from console to console, with no network, in some five seconds. Both must have opened this program the same
  way: the Homebrew Menu over the same game on both, or from the album on both. It takes the console's Wi-Fi for itself, so it is only on while the game asks.
- **Local network**: the consoles on the same Wi-Fi or cable, whatever each opened this program from, in a second or two.
- **Off**: none.

The versions of a game that are made to trade with each other are linked too, if each console has both files. When the
games haven't used the cable for a minute (some Game Boy ones: ten) it is let go (sending the same thing over and over, as some do while each plays alone, is no use); who leaves by hand isn't linked again until the game has stopped
asking. An Advance with no cartridge goes by itself to whoever has one, or to a GameCube's port. Up to four Advances meet so; once the last one has been
there for two minutes nobody else comes by itself, since those who play may be in the middle of a match. To a room made by hand only the same game goes by itself, and it isn't let go.

The rest is done by hand. In the menu, **Multiplayer**:

- **Several players at this console:** the same game two to four times (two on a Game Boy), the screen divided, a controller each (a single Joy-Con
  sideways will do) and a save each: the others' are `<name>.p2.sav`...; the first time, a copy of the first player's.
- **A room made by hand** (**Make a room**, and **Look for rooms** on the others): up to four players in all, some of them at the same console too (two at each of
  two consoles).
- **A GameCube's controller port:** an Advance plugged to a game that Cachalote runs on another console. If that one hasn't
  got the game's file, this one sends it (some seconds); it stays in memory there, not on the card.

Every console runs every machine, and only buttons cross the network, two frames or more ahead of their use (`session.h`): a game may use the cable as it likes.
So each needs the file of every game in the room (but for a GameCube's, which is sent it); if two consoles ever differ, all begin again from each player's own machine. While linked there is no loading of states, and no fast
forward with others far away.

How a console knows what the game wants (`Wants`), measured with some two hundred games: an Advance's keeps the port set for others with its interrupt on for
as long as it looks for them, and only then. A Game Boy's says less, since one in four leaves the port waiting for another's clock from the start: those only
listen, and go to a console that asks; one that begins a transfer asks. (Not by the local wireless, which isn't turned on for that: there both players choose
their game's link mode.) Whoever asks listens for a room for a second, some three by the local wireless, and then makes one, and goes on listening; of two
lone rooms the one of the smaller number stays (`Session::tend`). What the local wireless is told takes it up to seconds: a thread of its own waits for it.

Linked machines run apart for a turn, then wait for each other (`Cable::stretch`). A turn is shorter than the shortest transfer they may begin: 4096
cycles with several consoles at a time or when nobody has touched the port for a frame, 1024 or fewer otherwise. A change to that changes what a
machine does, so it needs a new `k_link_version`. `-J none` gives the second machine no cartridge, for the games that send their own program.

For who writes the GameCube's side: `joyport.h`.

## How the code is translated

`rec_gba.cpp` (ARM and Thumb) and `rec_gb.cpp` (SM83). Before the game starts:

1. **The search.** From where the cartridge begins, every branch, call and return point; for the Advance also the tables of jumps and every word
   of the image that points to something that reads as a function to its end.
2. **The blocks.** A run of instructions up to one that surely leaves it, with the console's registers in the host's and the host's flags as the
   game's. Only the flags something may read are made. Blocks jump straight to one another.

What the search can't see (an address made by a sum, a bank known only by the program) is translated when it is first reached and written to
`learned.bin`, so that the next start has it. On the Advance, code copied to memory is translated as it is reached and again when it is written
over; code written over again and again is interpreted. On the Game Boy, code in memory is always interpreted: it is a few instructions.

**Time is exact to the instruction.** A block takes its instructions' cycles on entering, and each access its region's. A block that might not end
before the next event (a line, a timer, a DMA) isn't entered; the interpreter goes up to the event. An access to a register sees the time it would
have. So the translated game and the interpreted one are the same machine, cycle by cycle, which can be checked.

## Simulate a real GBA

An option of each Advance game (the menu, Advanced options), off at first; kept as `3ds-nx/gba/<game>/exact.txt`. For the few programs that measure the
console and refuse to go on, or go wrong, when the numbers aren't its own. The game is interpreted (`gba_exact.h`), an access of the bus at a time:
the two instructions already fetched, the cartridge's order and its prefetch halfword by halfword, multiplications by their size, the cycles a timer,
a DMA and an interrupt take to begin; and its pictures come at 59.73 a second instead of the display's 60. Rounds of a loop that only waits are
skipped, which changes nothing (`-L` runs them all, to compare).

It gives the numbers a program with its own table of a real console's asks for: eight loads from a register with the prefetch on and off (24 and 51
cycles), 4096 cycles on each timer at each of its speeds, and code that writes over the instruction about to be done.

## Checking it

`pc/main.cpp` runs a game with no window. `-x` keeps every flag, `-h 100` prints a sum of the picture, memory and sound so far every 100 frames: the
sums of a build with the translator (AArch64, under qemu) and of one without (`rec_none.cpp`) must be equal. `-c` runs an interpreted machine beside
the translated one and stops at the first block that leaves them different. `-S 400` saves a state at that frame and runs what follows twice. `-R parts` plays the game twice, one of them
stopped at random moments, as a cable does: both must stay the same. `-e` simulates the
console, and `-E 40` turns that on and off every 40 frames. `-j 2` links two machines (`-T 2`: on two threads), `-R host`, `-R join` and `-R split` play a session
between programs on the PC, `-R auto` is a console where nobody touches the menu, `-R gamecube` is a GameCube's side, and `-W 384x216` draws what is around the picture. `pc/keys_test.cpp` tries the buttons' rules.

## Files

| | |
|---|---|
| `gba_exact` | simulating the console: the bus and the prefetch |
| `gba*.cpp` | the Advance: processor (interpreter), memory and DMA and timers, picture, sound, BIOS calls, cartridge |
| `gb*.cpp` | the Game Boy and Color: the same; cartridges MBC1, 2, 3, 5, 7 and HuC1 |
| `psg`, `blip` | the four channels both have, and sound as steps without false tones |
| `rec*` | the translators; `rec.h`: the memory for code on each console |
| `archive` | a game out of a `.7z` or `.zip` |
| `game` | a game being played: its files, states, colours |
| `cable` | up to four machines on one cable, each on a core if there are several. A machine that goes from one core to another has its code refreshed there first (`code_here`): the Switch 1 does it by itself, the Switch 2 and the emulators don't |
| `net`, `session`, `joyport` | messages between consoles; playing linked; the GameCube's side |
| `wide` | what is seen around the picture |
| `names.h` | what is a game's file, and what its save and folder are called |
| `switch/` | the way in (`gba_play`), menu, buttons, picture (deko3d, drako3d), filters, sound |

## Not done

- The Advance's cartridges with a tilt, light or gyro sensor. Rumble. The Game Boy's infrared port and printer, the Advance's wireless adapter.
- Translated, the Advance's prefetch is an estimate, and the speed a game asks of its cartridge (WAITCNT) is found once, by running its first
  moments. "Simulate a real GBA" does both as they are.
- Simulated: the waits of video memory while the picture is drawn, a DMA cut by another of higher priority, and the BIOS's calls, whose times are
  reckoned and which no interrupt cuts.
