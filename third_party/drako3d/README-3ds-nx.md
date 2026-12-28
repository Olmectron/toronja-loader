# drako3d in 3ds-nx

drako3d (https://github.com/ouncebrew/drako3d, zlib licence: LICENSE) is deko3d's API for the Switch 2's GPU
(Ampere, GA10F). 3ds-nx's deko3d renderer (port/switch/dkgl.cpp, gl_backend.cpp with -DDKGL) is built over it for
the Switch 2 (`build_switch.py --target switch2 --backend both` or `drako3d`), with -DDKGL_DRAKO.

Copied from `7ee3311` (0.5.1): `include/`, `source/`, `LICENSE`, `README.md`, unchanged. `compat/deko3d.h` is
3ds-nx's own: it includes `drako3d.h` under deko3d's header name, which dkgl.cpp and banner_dk.cpp include.

`build_switch.py`'s `drako3d_items` compiles it as its Makefile does with `GPU_ARCH=ampere`: each file name once,
from the first of `source/ampere/`, `source/maxwell/` and `source/` that has it (the Makefile's VPATH order), with
`-DDK_GPU_AMPERE=1` and libounce's headers.

`generated/` holds what that Makefile writes with drakotools (https://github.com/ouncebrew/drakotools: `drakodef`,
`drakomme`), which devkitPro doesn't ship. drakotools builds with meson, flex and bison (on Linux or in WSL). Then:

    sh generate.sh <drako3d checkout> generated

(`generate.sh` here: each `.def` and `.mme` taken from `source/ampere/` before `source/maxwell/`, as the Makefile's
VPATH does; `drakomme --isa=turing`; `method_names.h` by `source/ampere/method_names_gen.py`.) Run it again after
updating `source/`.

Its shader compiler is uam2 (https://github.com/ouncebrew/uam2, on Mesa's NAK): a PC tool, built on Linux (meson,
ninja, Rust with bindgen and cbindgen, flex, bison, python3-mako, SPIRV-Tools, libdrm, expat, zlib, zstd). On
Windows it runs in WSL (`tools/switch/dk_shaders.py`'s `uam2_command`: `wsl -e uam2`; THREEDS_NX_UAM2 and
THREEDS_NX_WSL to choose another path or distribution). The Switch 2's shaders have folders of their own:
`port/switch/dksh2` (the fixed ones, `python tools/switch/dk_shaders.py --target switch2 fixed`), the card's
`3ds-nx/dksh2`, and each game's `3ds-nx/cache/<title id>/shaders2.bin`.

The console compiles a shader the card doesn't have with uam2's runtime library, built with Mesa's GLSL compiler in
it (`third_party/uam2rt`: upstream's libuam2rt takes SPIR-V, and the renderer's shaders are GLSL), as a Switch does
with uam: on the compile thread, the stand-ins (the uber shader, or the vertices on the CPU) drawing meanwhile, the
result kept in the card's pack. An NRO built without that library leaves such a shader to the PC: its text in
`3ds-nx/dksh2`, compiled by `dk_shaders.py sync` or at the game's next build.

Changed here: `dkImageLayoutInitialize` (`source/dk_image.cpp`, marked `3ds-nx patch 3`) gives images 6 to 8 rows tall blocks of one
gob, as the texture unit reads them (`third_party/deko3d/README-3ds-nx.md`).

`Swapchain` (`source/ampere/dk_swapchain.cpp`, `3ds-nx patch 4`) asks the display for a free slot of the layer before each present and
before taking the last image off, as libounce's `cpu_window.c` does. 0.5.1 gives every image a fixed slot and never asks.

`drako3d_next_beat` (the same file, `3ds-nx patch 5`) returns as the display takes the next picture, at one of its VBlanks: nothing else
tells a program of the console's when they come.
