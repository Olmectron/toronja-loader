# Graphics options

In a game's menu (**+ and −**), **Graphics**; for a 3DS game, also in the screen before it. In a Game Boy's, hold **Y** to see the game while you choose.

## Which games have what

| | 3DS | DS | Game Boys |
|---|---|---|---|
| Resolution of the 3D | 1x to 5x (9x on a Switch 2) | 1x to 6x | – |
| Dynamic resolution | Yes | – | – |
| Picture to the TV | Yes | Yes | Always the television's |
| FSR 1 | Yes | – | – |
| Frames in between | Yes | – | – |
| Picture filters | Yes | Yes | Yes |
| [Aspect ratio](#aspect-ratio): original, 16:9 wider, 16:9 stretched | Yes | Yes | Yes |
| Colours of the original screen | – | – | Yes |

Each game keeps its own (the Game Boys' share them), and **General, Restore default options** puts them back.

## Resolution

**Resolution (handheld)** and **Resolution (docked)** are how many times the original's the game is drawn at: a 3DS's top screen is 400x240, a DS's 256x192. Only
3D gains from it: text and flat drawings have the pixels they were made with.

Without a choice, a 3DS game is at 2x in the hands and 3x in the dock on a Switch, and at 3x and 4x on a Switch 2. More than the screen can show costs GPU time for
smoother edges; if a game slows down, lower this first.

**Dynamic resolution** (off by default) keeps what you chose while the GPU can. Where it can't, only the top screen's 3D scene goes down, in small steps, to 75% or 50%
of it at the least, and it goes back up by itself. It isn't used together with frames in between.

## Picture to the TV

How many lines the console sends to the television. **Automatic** is as many as it has: up to **1080p** on a Switch and **4K** on a Switch 2. It can be held at 720p,
1080p, and on a Switch 2 1440p and 4K. In the hands it is always the console's own screen's. The Switch's OpenGL renderer stays at 720p.

It is apart from the resolution: a game drawn at 2x goes out at 1080p too, enlarged once and not twice.

## FSR 1

AMD's FidelityFX Super Resolution 1 enlarges the screens with their edges kept clean.

| | |
|---|---|
| **Light** | One pass, only where there are edges. The one to try first on a Switch |
| **Full** | The whole of it, and sharpened |
| **Full, sharper** | The same with more sharpening |

It costs GPU time at each frame. A picture filter takes its place: they aren't used together.

## Frames in between

Made frames, halfway between each two of the game's. The picture comes a little later, and the GPU draws more.

| | |
|---|---|
| **60 fps, from 30** | For a game that runs at 30 |
| **60 fps, drops filled** | For a game that runs at 60 and misses some |
| **30 fps, drops filled** | The same at 30 |
| **30 fps, forced** | Holds the game's picture at 30 |
| **Up to 120 fps** | A Switch 2 in the hands, whose screen reaches 120 Hz |

## Picture filters

How the pixels are drawn on this screen. The same ones for every kind of game:

| | |
|---|---|
| **CRT television** | A curved tube: lines thicker where it is brighter, coloured stripes and a little glow |
| **Scanlines** | A flat screen with a dark line between each two of the picture's |
| **Old TV cable** | A television by its antenna cable: the colours run into each other |
| **Portable's LCD** | A portable's screen from near: red, green and blue in each pixel, and the gaps between them |
| **Dot matrix** | The first portables' screen: each pixel a dot, with its shadow on the panel |
| **In the sun**, **In the shade** | A portable's screen with no light of its own, in the sun or in the soft light of a room |
| **Smooth edges** | The steps of slanted lines as straight edges |
| **Glow** | Bright things shine over what is around them |
| **Painting** | Flat strokes of colour, as with a brush |
| **Toy bricks** | The picture built with small bricks |

On a Switch some are heavy for a game that is near its limit: the filter's row says which. While the game runs, **Measured now** says how much of the graphics chip's time
the chosen one takes.

### Your own

Each filter is a small text file (`.glsl`) in `/3ds-nx/filters`. Copy yours there and it is in every game's menu. The ones above are there too, to be read and changed, and
`readme.txt` says what a filter can use. The shortest one:

```glsl
// name: My filter
// about: What it does, in a line
vec3 filter_at(vec2 p) {
    return pixel(p);
}
```

`p` is the place in the screen, in the game's own pixels, and what is given back, its colour. If it can't be compiled the menu says so, and the game's log, why.

## Aspect ratio

The shape of the game's screen, the same for every console's games. 3DS and DS games have a row for each screen, **Aspect ratio (top)** and
**Aspect ratio (bottom)**, so that a game that is played on the bottom screen can have only that one at 16:9. Its own shape is the usual one; the others fill a 16:9
screen in two ways:

| | 3DS | DS | Game Boys |
|---|---|---|---|
| The original | **5:3 (original)**, **4:3 (original)** below | **4:3 (original)** | **3:2 (original)**, **10:9 (original)** |
| More of the game at the sides | **16:9, wider view** | **16:9, wider view (3D)**, or **(3D and flat)** | **16:9, wider view**, and up to 640x360 |
| The same picture, wider | **16:9, stretched** | **16:9, stretched** | **16:9, stretched**, **4:3, stretched** |

**The wider view is an experiment and can show glitches at the sides**: a game leaves out what its own console wouldn't show, so things can be missing there, or
appear all of a sudden. If a game looks wrong, choose another.

- **3DS, top**: the top screen is 16:9 in every layout, and 3D scenes show more at its sides. Menus and flat pictures are stretched a little. A game with a
  [16:9 patch](Mods.md#169-for-the-top-screen) uses it, which looks better. A game whose code is already changed for 16:9 has nothing to choose.
- **3DS, bottom**: up to 16:9 where the [layout](Screen-layouts.md) leaves room beside the bottom screen; **Bottom only** leaves the most. The wider view is for the 3D
  scenes some games have there: menus, maps and flat pictures stay as they are, at 4:3. **Stretched** widens anything.
- **DS**: where the layout leaves room beside a screen, or above and under it; **Top only** and **Bottom only** leave the most. With **3D and flat**, 2D scenes too, and
  the flat places some games draw with the 3D: what the game showed before stays around the screen, what it hasn't shown yet is black, and the characters out there
  aren't seen until they come in.
- **Game Boys**: the places already seen stay drawn around the screen. For games seen from above and the like.

Screens with [a picture around them](Screen-layouts.md) keep their shape in 3DS and DS games.

## The Game Boys' own

| | |
|---|---|
| **Lines between pixels** | A dark line around each pixel, light or strong. With no filter |
| **Colours** | As the game has them, or as its console's own screen showed them. For a Game Boy's, what its four greys are shown as |
| **Mix with the last one** (Advanced options) | For games that show something every other picture so that it looks see-through |

## 3DS games: renderers and the rest

| Console | Renderers |
|---|---|
| Switch | **deko3d** (the usual one), OpenGL |
| Switch 2 | **drako3d** (the usual one), OpenGL over Vulkan, or the CPU |

They are chosen in the screen before the game. **Advanced options**, in the menu, has what is only for a game with a fault: **GPU effects**, **Vertex shaders**, **Exact vertex
depth**, **Second core**, **Shader compile**.

The first time a game shows something new there can be a short pause: a shader being made. It is kept. [Shaders](PC-tool.md#shaders) says how to take them to another console.

## What it is doing

**General, Show FPS, Show resolution** and **Show clocks and load** put them in a corner. The menu says which clocks it recommends for a 3DS game, and it never changes them.
