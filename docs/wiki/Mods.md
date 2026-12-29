# Mods, textures, cheats and layouts

`<TITLE ID>` is always the **game's**, also for a mod of its update.

| What | Where | Turned on |
|---|---|---|
| Mods | `/3ds-nx-mods/<TITLE ID>/<a name>/`, or a `.zip` there | **X** on the game, one by one |
| A mod that is always on | `/3ds-nx/mods/<TITLE ID>/` | By being there |
| Textures | `/3ds-nx/textures/<TITLE ID>/`, or `/3ds-nx/load/textures/<TITLE ID>/` | By being there |
| Cheats | `/3ds-nx/cheats/<TITLE ID>.txt`, or `/3ds-nx/cheats/<TITLE ID>/cheats.txt` | In the game's menu, one by one |
| Screen layouts | Made in the game's menu, or `/3ds-nx/games/<title id>/layouts.txt`, or in the always-on mod's folder | R3, or the settings |

## Mods

Taken as they are made for Luma3DS or an emulator. A mod's folder may have, at any depth:

- `luma/titles/<TITLE ID>/`, or straight its contents;
- `code.bin`, `code.ips` or `code.bps`, and `exheader.bin`, also inside `exefs/`;
- `romfs/` (whole files) and `romfs_ext/` (`.ips` and `.bps` patches);
- textures: `tex1_*.png`, with or without `pack.json`.

A `.zip` is unpacked beside it the first time it is turned on. A mod with several versions in it asks which one to use, unless its patch says which
version of the game it is for.

**Not possible:** Luma plugins (`.3gx`), which change the game while it runs.

**Order.** The game, then its update, then the always-on mod, then those turned on, in the order of the options' list. The last one wins for the same
file. Two mods that change the game's code can only go together if their patches don't touch the same places.

A code patch is made for one version of the game. If it doesn't fit, it is said and the game doesn't start with it: turn the update on or off, whichever
the mod asks for.

## Cheats

Written as for an emulator or Luma's, in a text file:

```
[A cheat's name]
XXXXXXXX YYYYYYYY
XXXXXXXX YYYYYYYY
```

Turn each on in the game: the menu (+ and −, short), Cheats. The choice is kept for the game. The "Cheats" setting turns them all off at once and
remembers which were on.

## Layouts

`layouts.txt` adds arrangements of the two screens to the ten every game has: see [Screen layouts](Screen-layouts.md). A widescreen mod's own come with the mod
when it is the always-on one.

### 16:9 for the top screen

Toronja Loader carries the build tool's 16:9 patches (ten games so far), with nothing to copy. A game that has one gets two more
layouts, **16:9 with touch screen** and **16:9 top only**. The patch is on **only while a layout with a 16:9 top screen is the
chosen one**: in every other layout ("Top only" and the rest) the game is as it always was, picture and proportions. Changing layout
with R3 turns it on and off as you play. Games keep the screen's proportions from when a scene began: the ones they keep are changed
too, but if the picture doesn't follow at once it does at the next scene. Starting the game in the layout you want is always right.

A layout of your own with a 16:9 top screen (`wide` at the end of its `top` line, or drawn so in the PC tool) turns the patch on too.

**[Aspect ratio (top)](Graphics.md#aspect-ratio), 16:9, wider view** in the game's menu turns the patch on too, in every layout.

A wider picture can show glitches at the sides: that is why it is kept to those choices. The game's options have the row **16:9 for
the top screen** to leave the patch out altogether (from nx2-flow, the option of the same name, or `--wide off`); the game is
prepared again, in seconds.

One of the ten games' patches can't be turned on and off while the game runs: for that game it is on in every layout, as a patch
made on the PC is.

A line `wide = 1` in `layouts.txt` says the game's picture is 16:9 (a widescreen patch or mod is in): the top screen then has
those proportions in every layout, the program's own included. Without that line a 16:9 top screen only stretches the picture,
unless **Aspect ratio (top)** is at **16:9, wider view**.
