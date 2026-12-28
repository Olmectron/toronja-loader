# Screen layouts

A 3DS and a DS have two screens, and the console has one. A layout says where each goes. **R3** (the right stick pressed) goes to the next one while you play, and its name shows
in a corner.

## The ones every game has

| Layout | What you see |
|---|---|
| **Side by side** | The top screen on the left, the bottom one on the right |
| **Large top** | The top screen large, the bottom one small beside it |
| **Large bottom** | The other way round |
| **Top only**, **Bottom only** | One screen, as large as fits |
| **Stacked** | The top screen above the bottom one, as on the original |
| **Upright (right up)**, **Upright (left up)** | For the console held like a book: both screens turned |
| **Hybrid** | The top screen large, and both small beside it |
| **Overlay** | The top screen as large as it goes, the bottom one small over a corner. Its size, its opacity and its corner are in the menu |

3DS games with a [16:9 patch](Mods.md#169-for-the-top-screen) get two more, for their wider picture. [Aspect ratio](Graphics.md#aspect-ratio) makes the screens 16:9 in
the layouts there are, for any game.

In a game's menu (**+ and −**), **Screens**:

- **Screen layout** chooses one.
- **Show: …**, one row for each, says which ones this game has. The ones that are off are left out of R3 too. The other games keep them.
- **Controls** has a combination of buttons to swap the two screens in any of them (3DS games).

## Your own, on the console

**Screens, Edit this layout** or **Make a new layout**. The screens are moved over the running game:

| | |
|---|---|
| Left stick, arrows, or a finger | Move the screen chosen |
| Right stick, or a finger on its corner | Its size |
| L and R, or a touch | The next screen |
| Y | Turn it a quarter |
| X | The rest: opacity, proportions, another screen, the picture around them, its holes, the name, for every game or for this one |
| + | Save |
| B | Leave without saving |

A screen can be there more than once, up to eight in a layout, and touch works on every bottom screen shown. One of the program's own isn't changed: it is copied first.

### A picture around the screens

Copy a PNG, a JPEG or a BMP to **`/3ds-nx/layouts/pictures`**: a frame, a console, a wallpaper. Then, in the editor, **X** chooses it.

- **Screens into its holes** looks for the places the picture leaves for the screens, and they go there by themselves: the see-through ones first, else large ones of a single colour.
- **The picture goes** behind the screens or in front of them. In front, its holes cut them: round corners, a glass.
- 1280x720 is shown as it is. Another size is enlarged or reduced until it fills the console's.

The Game Boys' games have one screen: **Screens, Screen size** and **Picture around it**, from the same folder. There is one picture for the Advance's games and another for the Game
Boy's.

## Your own, on a PC

3ds-nx's tool draws them with the mouse and sends them to the card, with their pictures: [With the PC tool](PC-tool.md).

## Your own, by hand

A text file with one or more layouts:

```
layout = Stacked
top = 240 0 800 480
bottom = 480 480 320 240
```

| File | For |
|---|---|
| `/3ds-nx/layouts/3ds.txt` | Every 3DS game |
| `/3ds-nx/layouts/ds.txt` | Every DS game |
| `/3ds-nx/games/<name>/layouts.txt` | One game: the title id of a 3DS's, the name in small letters of a [DS's](DS-games.md#its-files) |
| `/3ds-nx/mods/<TITLE ID>/layouts.txt` | What a 3DS mod brings |

- Each `top` or `bottom` line is **x y width height** in a picture of 1280x720, the same on every console.
- A fifth number is the opacity in per cent (10 to 100): `bottom = 960 480 320 240 60`.
- A sixth turns it clockwise, 90, 180 or 270: `top = 0 0 432 720 100 90`. Width and height are then those of the turned screen.
- Screens are drawn in the order written: a later one covers an earlier one.
- `picture = frame.png` puts a picture around them, from the `pictures` folder beside the file or from `/3ds-nx/layouts/pictures`, and `picture = frame.png front`, over them.
- `wide = 1` says that the game's picture is 16:9 (a wide-screen patch or mod is in): the top screen then has that shape in every layout. `wide` at the end of a `top` line, only there.

Names are plain letters, 24 at most. Three screens or more cost nothing with the usual renderers.
