# Settings

Each game has its own. They are changed in the game's menu (**+ and −**) and, for a 3DS game, in the screen before it (**Y**) or in nx2-flow. What each does is in
[Graphics options](Graphics.md), [Screen layouts](Screen-layouts.md), [Controls](Controls.md) and [Playing with others](Multiplayer.md).

| Games | Where they are kept |
|---|---|
| 3DS | `/3ds-nx/launch/<title id>.txt` |
| DS | `/3ds-nx/games/<name>/options.txt` |
| Game Boy, Color, Advance | `/3ds-nx/gba/options.txt` and `keys.txt`, for all of them |
| The list and the menus' colours | `/3ds-nx/theme.txt` |

The rest of this page is for the 3DS's games.

Holding **B** while a game starts shows the start screen when it is turned off.

## Arguments

For other programs that start a game (nx2-flow's plugin uses these):

| Argument | |
|---|---|
| `--game <file or title id>` | The game. Without it, the list opens |
| `--return <nro>` | Where to go when its menus are left |
| `--update on\|off`, `--dlc on\|off` | Kept as the game's choice |
| `--options` | Its options first (mods, update, DLC, installation) |
| `--set <name>=<value>` | One setting, as many times as needed. Over the saved one for that start, and not saved |

## Names for `--set`

| Name | Values |
|---|---|
| `renderer` | Switch 2: `drako3d`, `zink`, `software`. Switch 1: `deko3d`, `opengl` |
| `res_handheld`, `res_docked` | 1 to 5 (to 9 on a Switch 2), times the 3DS's 400x240. Without a choice: 2 and 3 on a Switch 1, 3 and 4 on a Switch 2 |
| `output` | The picture sent to a television: 0 as many lines as it has (up to 1080 on a Switch, 2160 on a Switch 2), or 720, 1080, and on a Switch 2 1440 and 2160 |
| `layout` | 0 side by side, 1 large top, 2 large bottom, 3 top only, 4 bottom only, 5 stacked, 6 and 7 upright, 8 and on the game's own, then Hybrid and Overlay |
| `dynamic_res` | 0 off, 1 down to 75%, 2 down to 50% |
| `fsr` | 0 off, 3 light, 1 full, 2 full and sharper |
| `filter` | A picture filter by its file's name (`crt.glsl`), in FSR 1's place; nothing: none |
| `fps60` | Made frames: 0 off, 4 drops of 30 filled, 5 forced 30, 1 from 30 to 60, 2 drops of 60 filled, 3 up to 120 (Switch 2) |
| `language` | -1 the console's, 0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish, 6 Chinese (simplified), 7 Korean, 8 Dutch, 9 Portuguese, 10 Russian, 11 Chinese (traditional) |
| `save_slot` | 1 to 9 |
| `cheats`, `show`, `show_fps`, `show_res`, `show_stats`, `shader_bar` | 0 or 1. `show`: the start screen |
| `fast_loads` | 0 as a 3DS, 1 twice, 2 four times, 3 the fastest |
| `second_core`, `precise_position` | -1 the game's own, 0, 1 |
| `new_3ds`, `one_eye`, `gpu_effects`, `gpu_vs` | 0 or 1 |
| `local_play` | 0 off, 1 local wireless (LDN), 2 local network |
| `start_view` | 0 the 3D banner, 1 the icon |
| `l3_action`, `r3_action` | What a click of the left and of the right stick does: 0 nothing, 1 the pointer for the bottom screen, 2 the next layout, 3 the menu, 4 the two screens swapped, 5 the 3DS's lid |
| `pointer_stick` | The stick that moves the pointer: 0 the right one, 1 the left one |
| `buttons` | The console's button for each of the 3DS's, in the order A, B, X, Y, up, down, left, right, L, R, Start, Select, ZL, ZR: fourteen different numbers of A 0, B 1, X 2, Y 3, up 4, down 5, left 6, right 7, L 8, R 9, + 10, - 11, ZL 12, ZR 13, L3 14, R3 15 |
| `combos` | The button, or the buttons held together, for the next layout, the screens swapped, the lid, the pointer and the menu: easier to choose in the menu, **Controls** |
| `sleep_lid` | 1: the console put to sleep is the 3DS's lid closed, and woken, opened. 0: it isn't |
| `overlay_size`, `overlay_opacity`, `overlay_corner` | The Overlay layout's small screen: width in per cent (15 to 50), opacity (10 to 100), corner (0 bottom right, 1 bottom left, 2 top left, 3 top right) |
| `log_level` | 0 crashes only, 1 normal, 2 detailed |

A value that isn't one of these is left out, and so is another console's renderer.
