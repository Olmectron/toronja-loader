# Settings

Each game has its own, in `/3ds-nx/launch/<title id>.txt`. They are changed on the start screen (**Y**), in the game's menu, or in nx2-flow.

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
| `res_handheld`, `res_docked` | 1 to 5, times the 3DS's 400x240. Without a choice: 2 and 3 on a Switch 1, 3 and 4 on a Switch 2 |
| `layout` | 0 side by side, 1 large top, 2 large bottom, 3 top only, 4 bottom only, 5 stacked, 6 and 7 upright, 8 and on the game's own |
| `fsr` | 0 off, 3 light, 1 full, 2 full and sharper |
| `fps60` | Made frames: 0 off, 4 drops of 30 filled, 5 forced 30, 1 from 30 to 60, 2 drops of 60 filled, 3 up to 120 (Switch 2) |
| `language` | -1 the console's, 0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish, 6 Chinese (simplified), 7 Korean, 8 Dutch, 9 Portuguese, 10 Russian, 11 Chinese (traditional) |
| `save_slot` | 1 to 9 |
| `cheats`, `show`, `show_fps`, `show_res`, `show_stats`, `shader_bar` | 0 or 1. `show`: the start screen |
| `fast_loads` | 0 as a 3DS, 1 twice, 2 four times, 3 the fastest |
| `second_core`, `precise_position` | -1 the game's own, 0, 1 |
| `new_3ds`, `one_eye`, `gpu_effects`, `gpu_vs` | 0 or 1 |
| `local_play` | 0 off, 1 local wireless, 2 same network |
| `start_view` | 0 the 3D banner, 1 the icon |
| `l3_action`, `r3_action` | What a click of the left and of the right stick does: 0 nothing, 1 the pointer for the bottom screen, 2 the next layout, 3 the menu |
| `pointer_stick` | The stick that moves the pointer: 0 the right one, 1 the left one |
| `log_level` | 0 crashes only, 1 normal, 2 detailed |

A value that isn't one of these is left out, and so is another console's renderer.
