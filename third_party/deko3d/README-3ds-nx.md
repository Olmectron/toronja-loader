# deko3d in 3ds-nx

deko3d 0.5.0 (devkitPro, zlib: `LICENSE`), copied as it is from SwitchWaker
(https://github.com/centollOS/SwitchWaker, `switch/deko3d` at commit `1080514`, 2026-11-03), which took it from
SwitchWakerHD with two fixes and the files upstream's Makefile generates with devkitPro's dekotools (`generated/`).
`PATCHES.md` is theirs and says what each fix is and how `generated/` was made.

The two fixes (marked `SwitchWakerHD patch N` in the source):

1. `dkCmdBufBindBlendStates` sent the colour's destination factor as the alpha's. 3ds-nx drew such blends in two
   passes (`port/switch/dkgl.cpp`, `draw_blended`); with this copy they go once (`dkgl_single_blend = 1`).
2. `CmdBuf::clear` lost every control memory chunk but the newest: memory that grows with each frame that needs
   more than one chunk.

A third one, ours (marked `3ds-nx patch 3`; `third_party/drako3d` has it too):

3. `dkImageLayoutInitialize` gave an image 6 to 8 rows tall blocks of two gobs. The texture unit shrinks them to one, the copy engine
   doesn't, so all but the first 64 bytes of each row were written past where they are read from: a 32x8 texture kept what its memory
   held before in its right half.

Built by `tools/switch/build_switch.py --backend deko3d` (`deko3d_items`), its debug variant unless `DK_RELEASE=1`,
in place of devkitPro's `libdeko3dd.a` / `libdeko3d.a`. The DS's and the Game Boys' parts of the NRO (`apart`)
and `build_ds.py` use it too.

Not fixed here: after an indexed draw with a vertex offset, the draw macro leaves the base vertex register wrong
for later draws. `dkgl.cpp` never passes a vertex offset (it moves the arrays' start instead).
