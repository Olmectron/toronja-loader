# One prebuilt NRO for every game: feasibility

Status, 2026-12-17: built. [What there is now](#what-there-is-now) says what it does and what was checked; the [README](../README.md) how it
is used. How to use every part of it: [the wiki](wiki/Home.md). The rest is the study made before it and its stages as they were done: some of its "console" figures come from older logs, or are
estimates and say so. Games are described by size, never named.

## What there is now

| Part | Where |
|---|---|
| The card's files: CIA, CCI and CXI, keys, seeds, title data | `port/direct/dump.cpp`, `keys.cpp`, `crypto.cpp` |
| The 3DS's own files that games ask for (shared font, Mii data), from a copy of their folders | `port/direct/system_files.cpp` |
| A USB drive, read only | `port/switch/usb_switch.cpp` over nx2-flow's reader (`port/switch/usb/`) on a Switch 2, libusbhsfs on a Switch 1 |
| Settings given by the program that starts a game (`--set`) | `port/switch/launch_switch.cpp` |
| Games with their updates, DLC and mods; what each plays with | `port/direct/title.cpp`, `mods.cpp` |
| A decrypted copy of an encrypted file | `port/direct/install.cpp` |
| The translator | `port/translator/`, run by `port/switch/prepare_game.cpp` |
| The screens | `port/switch/games_menu.cpp` |
| The icon in a Switch 1's HOME menu | `port/direct/home.cpp` (the files), `home_picture.h` (its picture), `cover.cpp` (its covers on the net, by `port/switch/fetch_switch.cpp`), `port/switch/home_switch.cpp` (their installation); a Game Boy's pictures: `port/gba/opening.cpp`. Those in the list: `port/switch/list_covers.cpp` |

A game is read in place: its RomFS inside its `.3ds` or `.cia`, an update's over it, a mod's files over both. What the console makes is a few
MB in `3ds-nx/games/<title id>/` and the translated code, `code.nxm`. Its key is the program after its update and its code mods, so it is
made again only when that changes. An old SDK takes the RomFS tables to be one after another, whatever its header says: with files added by a
mod, the runtime gives the game a new front part with the four tables together (`fs.cpp`, `romfs_front`).

Time to prepare a game on a Switch 1, three cores at the loading clock:

| Translated code | Time |
|---|---|
| 46.9 MB | 11.2 s |
| 54.6 MB | 10.9 s |
| 61.7 MB | 15.6 s |
| 230.6 MB (174 CROs, 184,862 functions) | 51.2 s |

None left a function to the interpreter. A module then loads in 0.6 to 2.8 s at each start.

Checked:

| | On a console | On the PC |
|---|---|---|
| Games from `.3ds` | Switch 1 and 2 | yes |
| An update from a decrypted `.cia` | Switch 2 | yes |
| Code mods, files, textures, a `.zip`, a mod with versions | Switch 2 | yes |
| Encrypted game and its DLC, with a 3DS's own keys: installed, prepared, played to a level | Switch 2. The game was given the DLC's 5 parts; what it adds was not looked at in the game | yes |
| Encrypted games with a seed (2.3 and 3.7 GB) | **no** | all RomFS blocks match their hashes; prepared with its update and translated; without the seed, refused and said |
| Encrypted update: installed, prepared, its file deleted, played | Switch 2, with a test file of the fixed key (no key file needed) | hashes match, with the real keys too |
| An update copied, or taken away, after the game was prepared | **no** | noticed at the next start |
| The 3DS's system files taken from their folders | Switch 2 (18 files; a game that stopped without the font then ran) | yes |
| Going through the card's folders, a folder added | Switch 2 | |
| USB drive | **no drive tried on either console**; with none, it says so | |
| No keys: the notice, and any button back to nx2-flow | Switch 2 | |
| `--game`, `--options`, `--update`, `--set`, `--return`; leaving with the menu's keys | Switch 2 | |
| nx2-flow's plugin: list, icons, banner, options, start, back to nx2-flow from the menus | Switch 2 (nx2-flow b34ef93, 16e93f9) | |
| "Close game" straight back to nx2-flow | Switch 2 with drako3d: 5 times, the longest after 80 s of play. With OpenGL over Vulkan the renderer doesn't end, and it goes to HOME as before. Switch 1: **no**, off | |
| HOME menu icon | Switch 1 (2026-12-26): a 3DS game's, a DS's and an Advance's installed, opened, closed back to HOME, installed again with another name, and taken out. The covers from the net: only on a PC, the console tried has no internet | same structure, hashes and signature as the PC tool's, which hacBrewPack makes |
| The GodMode9 script | **no** (on a 3DS) | its commands against GodMode9's documentation |

**The question.** Today the PC builds one NRO per game. Could there be a single NRO, built once, that takes any game and either
starts it or prepares it on the console in a short first run?

**The short answer.** It looks feasible, and no hard blocker was found. Almost all of the runtime is already independent of the
game, and a game's code can live in a file of its own (tried on the PC, see [Module prototype](#module-prototype)). The big piece
of work is a native version of the translator that writes machine code with no assembler, no gcc and no Python. The shaders
can't all be prebuilt, but the console already makes the missing ones itself.

## The DS's games in the same NRO

`port/ds` is a program of its own: the DS's two processors with a translator to AArch64 that runs on the console (`jit.cpp`), its 2D and
3D, its sound, and a frontend (`port/ds/switch`). It shares no code, memory or thread with the 3DS's runtime. `build_switch.py`'s
`ds_part` links it, with a copy of deko3d or drako3d of its own, into one object where everything but `ds_play` is local, so no symbol of
either side can be taken for the other's. The list (`games_menu.cpp`, with `port/direct/nds.cpp` reading the banners) gives back the `.nds`
file chosen, and `main()` calls `ds_play` with it before any of the 3DS's runtime starts: the guest's memory, its renderer and its threads
don't exist in that process. For a 3DS game, what changes is a larger file (0.3 MB): the large buffers of the DS's side are taken when one of its games starts.

`tools/switch/build_ds.py --universal` still builds the DS's side alone, for tests.

## The Game Boys' games in the same NRO

`port/gba` ([its own README](../port/gba/README.md)) goes in the same way: `gba_part` leaves one object where everything but `gba_play` is local, with its own copy of deko3d or drako3d, and
`main()` calls it with a `.gba`, `.gbc` or `.gb` before any of the 3DS's runtime starts. `port/direct/gb.cpp` finds them for the list. The
shader compiler for the player's filters is the 3DS renderer's (`uam_compile_mem`). It makes the NRO 0.8 MB larger, and takes 0.04 MB of memory while
another console's game is played.

## What depends on the game today

`tools/switch/build_switch.py`, `--a64 --backend both`, logs of 23 games built on 2026-12-16 (4 cores / 8 threads, some builds
under other load):

| Step | Time | Depends on the game? |
|---|---|---|
| Recompiler (Python) | 11 to 166 s | Yes |
| Runtime, deko3d and shader compiler (260 files) | 4 to 31 s | Only `frontend_switch.cpp`: name and default options |
| Game code (assembler, and gcc for what is left in C) | 10 s at best, usually 60 to 240 s, 944 s at worst | Yes |
| Link and NRO | 4 to 53 s | Yes |
| Shaders | 9 to 593 s | Yes |
| Card layout | under 1 to 108 s | Yes |

The generated code asks the runtime for **seven symbols** (`g_mem`, `rt_preempt_flag`, `rt_preempt`, `rt_dispatch`, `rt_svc`,
`rt_undefined`, `rt_jmp_tail`; checked with `nm` on four games) and gives it a table of entries, plus optional tables of modules
(CROs) and classes. That is a small, clean border. The runtime already knows how to take the table from outside
(`RECOMP_MODULES` in `core.cpp`), how to add entries while running (`lazy_map`), and how to interpret code the recompiler missed.

## 1. Game code

### Options

| | A. Module made on the PC | B. Translated on the console, saved to the card | C. Translated while playing | D. Interpreter only |
|---|---|---|---|---|
| PC needed per game | Yes, but no NRO build | No | No | No |
| First start | Nothing extra | Seconds to a minute or two (estimate) | Stutters in every session, or a cache | Nothing |
| Speed while playing | Same code as today | Same code, once the backend covers everything | Lower: no whole-program knowledge | Far too slow for a whole game; fine as a net |
| New work | Small | Large | Large, or a library (dynarmic, 0BSD) | Exists |
| Role proposed | Stage 1, and the test reference for B | **The goal** | Only for code B missed | Safety net, as today |

A and B write **the same file format**, so nothing done for A is thrown away.

### Module prototype

Measured on the PC, with the objects of two games already built with `--a64`:

| | Small game | Large game |
|---|---|---|
| Link into a module that can load at any address | 1.2 s | 1.2 s |
| Module size | 21.0 MB | 58.9 MB |
| Entries | 24,764 | 71,408 |
| Addresses to fix on load | 24,768 (9 KB packed) | 71,415 (27 KB packed) |

One host program of about 100 KB, built once and knowing nothing of either game, loaded both in an emulated ARM64 machine, fixed the
addresses and ran each game's start. Against the repo's interpreter running the original code: the same 43 supervisor calls, with
the same number, `r0` and `sp`, after 137,939 and 218,616 original instructions.

Memory matched except for 28 words of 305,277 and 27 of 787,913, all in the stack. In the small game most of the differing words are zero
in the recompiled run and a saved register in the other, which agrees with how the fast code works (a function that saves a
register its caller already keeps doesn't load it first). Not every word was traced, so this is the likely reason, not a proof.

What this does **not** show: speed, the console's own loader, or anything past the first system calls (the answers to those calls were
stand-ins).

The small module shrinks from 21.0 to 4.4 MB with zlib level 1 and unpacks in 0.05 s on the PC.

### Stage 1, on the consoles

The test: `build_switch.py --universal` makes a NRO with no game inside, `make_module.py` makes a game's `code.nxm` from the objects of its
normal build, and `port/switch/game_module.cpp` loads it. `sdmc:/3ds-nx/universal.txt` names the game. The small game was used, and **the
same module file, byte for byte, on both consoles**. It started and played on both.

| | Switch 1, deko3d | Switch 2, OpenGL |
|---|---|---|
| NRO with no game, against the normal one | 12.2 MB, 33.2 MB | 19.1 MB, 41.3 MB |
| Module read (21.0 MB) | 261 ms | 38 ms |
| `code.bin` checked against the module | 93 ms | 28 ms |
| Addresses fixed (24,768) and mapped as code | 9 ms | 6 ms |
| **Total added to the start** | **363 ms** | **72 ms** |

Switch 2, the same steps with the universal NRO and with a normal NRO built from the same sources (means of the log's samples):

| | Universal | Normal |
|---|---|---|
| Title screen: frames a second / GPU thread / game code | 59.8 / 12.4 % / 14.9 % | 59.8 / 12.3 % / 15.0 % |
| In the game's hub: the same | 59.9 / 20.0 % / 23.0 % | 59.9 / 19.1 % / 22.9 % |

So no difference that can be told from noise. The save file was the same, byte for byte, before and after.

Switch 1, the universal NRO and then a normal NRO from the same sources, each played by hand for about three minutes. The play was not the
same, so only the log's samples with a like amount of drawing are compared (74,000 to 119,000 draws in 10 s; means):

| | Universal (10 samples) | Normal (13 samples) |
|---|---|---|
| Frames a second | 59.5 | 59.3 |
| GPU thread / game code | 50.6 % / 53.6 % | 48.8 % / 53.2 % |
| Time per draw, at about 100,000 draws | 15.7 to 16.4 us | 15.6 to 16.5 us |
| Frames a second in the sample at 6 s, while starting | 18.0 | 18.5 |

No difference here either. The universal run had one bad stretch, about 26 to 30 s in (4.5 to 14.5 frames a second), while the console compiled
shaders missing from its pack. The normal run came second and found 22 more shaders in the pack, so it was spared most of that: the order of
the runs explains it, but the runs were not repeated the other way round.

How it is mapped: on Switch 1 with the calls hbloader maps NROs with; on Switch 2 with kaiHEN's `ldr:ro` command 65017, which takes code
and data in one piece (kaiHEN from 2026-12-01 on has it; an older one was not tried). The module stays mapped until the program ends.

Not covered by this test: a large game, a game with CROs (both in the next section), coming back to the Homebrew menu with a module loaded (the program ends
through the applet manager, so it isn't needed today), and long sessions.

### From a `.3ds`, with large games

(As it was at this stage; `rom_file.cpp` and `universal.txt` are gone since.) Without `universal.txt`, the universal NRO lists the decrypted `.3ds` and `.cci` files in
`roms/3ds` (and `3ds-nx/roms`, `roms/n3ds`, `3ds`). For the one chosen, `port/switch/rom_file.cpp` writes the program and icon files once into
`3ds-nx/games/<title id>/` (a few MB), and the RomFS is read in place, inside the `.3ds`. The system archives are one set for every game, in
`3ds-nx/system_archives/`. The translated code still comes from the PC: `3ds-nx/games/<title id>/code.nxm`; a game without it is listed but doesn't start.

Run on Switch 1 (deko3d) by hand, with both modules still made on the PC:

| | Large game | Larger game, with CROs |
|---|---|---|
| Module | 58.9 MB, 71,408 entries | 109.6 MB, 95,816 entries |
| `.3ds` opened | 321 ms (first time) | 27 ms |
| Module read / `code.bin` checked / mapped | 715 / 234 / 24 ms | 1,326 / 203 / 44 ms |
| Played | 7 minutes | 10 minutes |
| Frames a second, median of the log's samples after 30 s | 55 | 30 (the game's own rate) |

Neither log has an error. The large game had slow stretches (13 to 30 frames a second in some samples), and there is no run of its normal NRO
to compare with, so this says that it works, not that it is as fast.

Checked on the PC: the program, header and icon files of both games are the same, byte for byte, as the PC tool's, in under a second;
the RomFS the same at 402 places in each; 310 files read through the runtime's own `fs.cpp` the same from a `.3ds` as from `romfs.bin`; a cut file refused.

Left for later: updates and DLC, `.cia`, and a game's own render settings (`render.txt`), which the PC tool still copies.

### The translator in C++

`port/translator/`, about the same parts as the Python one: `guest` (the program and the decoder), `cro` (the modules in the RomFS), `program`
(function discovery and the whole-program analysis), `emit` and `a64.h` (machine words, no assembler) and `module` (the `code.nxm` file). It has no C
left over: safe code, Thumb and every instruction in the table of the next section are lowered to AArch64 directly. What it can't do is left to the interpreter.

In the NRO, `prepare_game.cpp` runs it when the game's folder has no usable `code.nxm`: none, one made by another version of the
runtime or the translator, or damaged. The file is written under another name and renamed at the end, so a console turned off half way starts again.
The NRO now links zlib, for games that keep their CROs compressed.

On the PC (2 threads):

| Game | Functions | Instructions | File | Time | Peak memory |
|---|---|---|---|---|---|
| Small | 24,764 | 0.55 million | 21.5 MB | 0.3 to 0.7 s | 102 MB |
| Large | 69,769 | 1.50 million | 61.7 MB | 0.9 to 1.8 s | 275 MB |
| With 145 CROs | 93,215 | 3.07 million | 113.1 MB | 2.4 to 4.2 s | 499 MB |
| The largest, 189 CROs | 205,919 | 6.74 million | 249.7 MB | 9 to 11 s | 1,099 MB |

With the console/PC ratio of 8.5 measured for shaders, that would be 3 to 6 s for the small one and about a minute and a half for the largest, plus the writing.
That is an estimate: **it has not been timed on a console**.

Checks, all on the PC:

- 22 games translated. One function in all of them is left to the interpreter.
- The functions found, the CROs with their places, and the classes are the same as the Python recompiler's in the four games compared (the small one, the large one, and two with CROs).
- `test_translator.py`: the small game's module against the Python path's, function by function: the same.
- Differential test (`tools/recomp/difftest`: each function run in an emulated ARM64 machine against the C version of it, on random states). No failure in:

  | Game | Functions run |
  |---|---|
  | Small | 1 in 20: 1,239 |
  | Large | All 2,276 of the safe range, also entered half way at their return points; 1 in 25 of all: 2,791 |
  | With 145 CROs | 1 in 40 of the CROs': 1,227; all 618 in Thumb |
  | Two more | All their Thumb: 371 and 1,083 |

  `--one-nan` is new and needed for some: when an operation has two NaN operands, gcc may pick the other one, and the result can end up as half of a double.
  It makes every NaN the same.

Code from a mod that enlarges the program was checked later, on the PC, by the PC tool's side: in two games the tables are the Python path's
(27,600 and 32,172 entries), and the 17,793 and 23,798 functions that path writes as machine code are the same word for word. In the
differential test (21,475 functions of one, 14,618 of the other, one in two) a single one differed, in the sign of a NaN: gcc joins a
negation and a product, and the Python path's machine code does as this one.

Not checked: updates from a `.3ds`.

### `--a64` still uses C (the Python path)

Yes, for some functions. The assembly backend raises `Unsupported` and those functions go out as C for gcc. From the generated
folders of the 23 games, by number of functions:

- Games with no hand-written video decoder: 97.7 to 99.9 % assembly.
- Games with "safe" ranges (the decoder, or code from a mod): 81 to 98 % assembly.

By instructions the share is lower, since big functions fall back more often: 63 to 98 % over 13 games. The reasons, added up over those 13
(16.7 million instructions, 2.76 million of them in C):

| Reason | Functions | Instructions | What it takes |
|---|---|---|---|
| Calls into safe code | 10,080 | 1,291,000 | The backend already does this for calls through a register (`icall_maybe_safe`); extend it to direct calls |
| Safe code itself | 19,846 | 712,000 | A second, simpler mode: every register in memory |
| Jump table shape | 272 | 251,000 | One more table form |
| Custom VFP sync | 858 | 246,000 | Pass VFP registers in the call protocol |
| Too many VFP registers | 96 | 87,000 | Spill to the stack |
| Media instructions | 867 | 85,000 | About a dozen instructions |
| Thumb | 1,194 | 44,000 | The Thumb front end for this backend |
| `smlaxy` | 183 | 39,000 | One family of instructions |

A translator on the console can't carry gcc, so **this list has to reach zero**, or each leftover goes to the simple mode of the
second row. It also pays off today: in the slowest build (944 s of game code) the time was mostly gcc on the leftover C.

### A translator on the console

What it needs: the decoder, the function discovery, the whole-program analysis and the emitter, all now in Python, rewritten in C++,
with an encoder that writes machine words directly. `as` and `ld` are only used for encoding, labels and one table, so they
disappear. An encoder can be our own (the backend uses few instruction forms) or oaknut (MIT).

**Time.** Measured, the Python recompiler on one PC core: 4 to 14 s for discovery and 22 to 87 s for analysis and output, for 0.55 to
1.8 million instructions.

Measured, a C++ probe that is *not* a translator. It decodes, finds functions, computes liveness twice and writes words of about the
real amount (7 to 8 per instruction), but the words are not correct code and it finds fewer functions than the real one:

| Game | Instructions seen | Total on the PC | Peak memory |
|---|---|---|---|
| Small | 0.45 million | 0.25 s | 23 MB |
| Large | 1.16 million | 0.44 s | 55 MB |

That is 230 to 375 ns per instruction, file reading excluded. The console/PC ratio, measured with the same eight shaders in the same
compiler, is 8.5 (6.4 to 10.2).

Estimated from those, for the console:

| Game | Floor (probe x 8.5) | With 3 to 5 times more work than the probe |
|---|---|---|
| Small (0.55 million) | 1 to 2 s | 4 to 9 s |
| Large (1.5 million) | 3 to 5 s | 10 to 24 s |
| Largest in the collection (about 7.5 million, itself an estimate) | 15 to 24 s | 45 to 120 s |

Add the writing of 20 to 250 MB to the card (or a fifth of that, compressed). Several cores would shorten it, since the last part works on
each function alone. **Translation time is not the risk. The correctness of the rewrite is.**

**Memory.** Tens of MB plus the output, in an application with about 3.2 GB. The Python version's 1 to 3 GB comes from Python objects.

**CROs.** They sit inside the game's RomFS, some compressed or packed. The console translator has to read them from there and repeat
the fixed slots of `cro.py`. Known work, and several games need it.

**Coverage.** Some games need hints the PC finds by other tools (`functions.txt`, safe ranges, coroutine switches). These searches
must be ported too. Code still missed goes to the interpreter, as now, or is translated on the spot with the simple mode and added to
the saved file for the next start.

### Executable memory on the console

From the sources of libnx and nx-hbloader (stage 1 then confirmed the second point on Switch 1, and kaiHEN's own way on Switch 2):

- libnx `jitCreate` gives memory that can be written and then run, through CodeMemory or through process memory permissions. Plain firmware
  refuses CodeMemory inside one process; Atmosphère allows it, and hbloader checks and removes the hint when it doesn't work.
- hbloader itself maps every NRO with `svcMapProcessCodeMemory` and `svcSetProcessMemoryPermission`. A module can be mapped in the same way.
- A sibling project of ours runs two JIT compilers through `jitCreate` on Switch 1 and Switch 2. Two lessons from it: only a handful
  of such blocks per process, so use one big block; and on Switch 2 new code must be published explicitly before it runs.
- **Way out if all that fails:** the console writes a complete NRO (the prebuilt runtime plus the module in its code section) and asks
  hbloader to start it. That needs no special memory at all, and NROs of up to 250 MB already run this way today.

**Applet mode** (opening from the album) gives about 440 MB, and the emulated 3DS memory alone is 512 MB. It doesn't work today and
wouldn't here: it has to be opened as an application.

## 2. Shaders

What is already in place (this matters, as it is most of the answer):

- The fixed shaders are inside the NRO.
- The console already translates PICA vertex programs to GLSL and compiles GLSL to deko3d binaries with a built-in `uam`, in a low-priority
  thread, and keeps the results on the card.
- While one compiles, stand-ins draw: ten prebuilt general fragment shaders, and vertices on the CPU. The general shaders don't
  cover cube and shadow maps, procedural textures, more than four lights, w-buffer or inverted scissor.

**Can one common pack cover every game? No.** Measured:

| | Total | Different | Shared with another game |
|---|---|---|---|
| Fragment states met in play, 21 games | 19,398 | 18,949 | 0 to 23 % of each game's |
| Fragment shaders predicted by the PC, 24 builds | 38,686 | 33,663 | 2 to 18 %, typically |
| Vertex shaders predicted by the PC, 24 builds | 50,350 | 25,490 | 85 to 99.8 % among games with the same graphics library; 0 to 60 % otherwise |

The vertex ones do repeat, but they are translations of programs that ship inside the games, so a pack of them **can't be
distributed**.

**Can a general shader replace them all?** Not as the main path. Earlier notes of this project record about 4 fps at 4x with one demanding game
on general shaders alone. They are good as stand-ins.

**What the first play would cost.** Console compile times from logs: fragment 49 ms on average (104 shaders, 128 ms at most), 19 ms each in the
loading bar; vertex 775 ms on average (8 shaders). Games met from 25 to 1,346 fragment states (one, 10,181) and up to 152 vertex
programs. Estimated total for a usual game: from seconds to a few minutes, in the background, spread over the first play. The visible effect is short
stutters or lower speed the first time each effect appears. Three ways to soften it: let the PC tool keep making the pack for
those who want it, share packs between one's own consoles (exists), or later port the prediction to the console.

**Switch 2.** There is no on-console compiler for its deko3d format. The universal NRO would use OpenGL there, which compiles its own.

## 3. Game data

- **Reading the dump directly** is simple if it is decrypted. A `.3ds/.cci`, `.cxi` or `.cia` holds the RomFS in one piece, and `fs.cpp` reads
  `romfs.bin` by offset in a few places: it needs the file and a base offset. Code, header and icon are small and read at start. Encrypted dumps would be
  refused with a clear message; the project handles no keys.
- **Updates, DLC and system files** stay as separate files next to the game.
- **No rebuild already today:** RomFS mods, texture packs, cheats, data-only code patches, and per-game options
  (`sdmc:/3ds-nx/launch/<game>.txt`).
- **Better than today:** a patch that changes instructions is applied before translating. The saved file is identified by the hash of the patched
  code plus the translator's version, so a changed mod simply translates again. Patches that enlarge the code need the logic of
  `builder/mods.py` ported.
- **The entry in the home menu:** one NRO has one icon. It would need a game list inside, or small per-game forwarders.

## 4. What is gained and lost

| Gained | Lost |
|---|---|
| No PC, Python, devkitPro or gcc per game | A wait on the first start (estimated above) |
| A runtime fix reaches every game by replacing one file, with no rebuild | Stutters on the first play, until the shader cache fills |
| The NRO holds no game code, so it can be published as a build | gcc's optimisation of the functions that are C today (effect not measured) |
| Code mods without a rebuild | A version to keep in step between the saved code and the runtime |
| | Two translators to keep equal while the Python one lives |

Size on the card is about the same: the game's code moves from the NRO to its own file, and can be compressed.

## Risks

1. **The rewrite has bugs the Python version doesn't.** The largest risk. Answer: compare both outputs function by function on the PC for every game
   in the collection, and run the existing differential tests, before any console sees it.
2. **Executable memory for the largest games** (up to about 250 MB) fails on one of the consoles. 21 MB works on both; the complete-NRO way out exists.
3. **The module is slower than the linked NRO** (one extra load and jump per runtime call). Not seen on either console, with the small game.
4. **The C leftovers** turn out harder than the table suggests, mainly safe mode. Stage 2 is useful by itself, so it isn't wasted.
5. **Discovery misses code** in games nobody has prepared by hand. Answer: the interpreter, then translation on the spot.
6. **"Any 3DS game" is not what this gives.** A game still needs the services, sound and graphics the runtime supports. It removes the build, not the compatibility work.

## Recommendation

Go for **B, with A as its first step**: one prebuilt NRO, plus one translated-code file per game, written by the PC first and by the console
later. `--a64` only, no C. Not a general JIT, and not a common shader pack.

## Plan

| Stage | Work | Done when | Stops the idea if |
|---|---|---|---|
| **1. Smallest test** (done, on both) | Runtime NRO with no game inside, which loads a module from the card. Module made on the PC from an existing `--a64` build with no C trouble (the small game). | It starts and plays on the console; load time, frame times and memory compared with today's NRO of the same game | It can't be mapped, *and* the complete-NRO way also fails; or it is clearly slower |
| 2. No C (done in the C++ translator; the Python path keeps its C) | Close the table of leftovers in `a64.py` | gcc compiles no game code in any of the 23 games, and frame times hold | Safe mode can't keep the video playing well |
| 3. Native translator, on the PC (done) | C++ version with its own encoder | Same machine code as the Python path in every game | The rewrite never gets to equal output |
| 4. On the console (written, not run) | First start translates and saves; missed code on the spot; CROs | A game never built on the PC starts from its extracted files | Time or memory far above the estimate |
| 5. Comfort | Direct reading of `.3ds/.cxi/.cia`, game list, code mods, shader prediction | Copy a dump, choose it, play | - |

Stages 1 and 2 don't depend on each other. Each stage leaves something usable: after 1, runtime updates need no rebuild; after 2, PC builds are much faster;
after 3, the PC tool needs no Python recompiler or compiler for game code.

## Not checked

- On a console: real translation time, and a large module on Switch 2.
- The largest game: its instruction count and times are scaled from others.
- The probe left out CROs.
- Interpreter speed.
- Whether gcc's version of the leftover functions is faster than the assembly one would be.
