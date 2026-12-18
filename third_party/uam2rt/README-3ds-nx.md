# uam2's runtime library in 3ds-nx

`uam2rt.o` is the Switch 2's shader compiler for the console: [uam2](https://github.com/ouncebrew/uam2)'s runtime
library (`libuam2rt`: Mesa's NAK for the Switch 2's GPU), built **with Mesa's GLSL compiler in it**, as uam2's PC tool
has. Upstream's library takes SPIR-V only; 3ds-nx's renderer writes GLSL, so `uam2rt-glsl.patch` adds a build option
(`-Druntime-glsl=true`) and one function:

    void* uam2rt_compile_glsl(const char* source, Uam2rtStage stage, size_t* out_size, char** out_log);

`port/switch/dkgl.cpp` (with `-DDKGL_UAM2RT`) calls it for a shader the card doesn't have, on its compile thread, as it
calls uam on the Switch: the text in, the `.dksh` out, the same bytes the PC's uam2 makes from that text.
`tools/switch/build_switch.py` (`uam2rt_object`) links `uam2rt.o` into a Switch 2 NRO when this folder has it, and
builds an NRO that leaves those shaders to the PC when it doesn't (`THREEDS_NX_UAM2RT=0` for the same).

The patch also has Mesa's GLSL lexer given `<climits>` (it uses `LLONG_MAX`, which newlib's headers bring in no other
way). The library adds about 4 MB to an NRO. Each compile runs on a thread of its own with 8 MB of stack (Mesa's GLSL
compiler and NAK recurse): a fragment shader takes a few milliseconds on the console, a vertex program 50 to 250.

Licences: `LICENSE` (uam2's, zlib, and Mesa's, MIT). The object also holds Rust's standard library (MIT or Apache 2.0).

## What it is built from

- uam2 `57adc81` with `uam2rt-glsl.patch`; Mesa 26.3.0 as uam2's `subprojects/mesa.wrap` fetches and patches it.
- devkitA64 and libounce (`/opt/devkitpro`), meson 1.7 or later, ninja, flex, bison, python3-mako, bindgen, cbindgen.
- Rust (stable, used with `RUSTC_BOOTSTRAP=1` by uam2's own scripts) with the `rust-src` component:
  `rustup component add rust-src`.

## Building it (Linux, or WSL)

    git clone https://github.com/ouncebrew/uam2 && cd uam2 && git checkout 57adc81
    git apply <3ds-nx>/third_party/uam2rt/uam2rt-glsl.patch
    export DEVKITPRO=/opt/devkitpro
    bash cross/rust/build-std-sysroot.sh
    meson setup build-switch2 --cross-file cross/switch2.cross -Druntime=true -Druntime-glsl=true
    ninja -C build-switch2
    cd build-switch2/source && $DEVKITPRO/devkitA64/bin/aarch64-none-elf-ar x libuam2rt.a
    $DEVKITPRO/devkitA64/bin/aarch64-none-elf-objcopy --strip-debug libuam2rt.a.o <3ds-nx>/third_party/uam2rt/uam2rt.o

Two things met while building it here (2026-12-17):

- The checkout needs Unix line endings: `cross/rust/*.sh` are run as they are (`git -c core.autocrlf=false clone`).
- cargo 1.100 leaves the standard library's `.rlib` and `.rmeta` files in
  `target/aarch64-switch2-horizon/release/build/<crate>/<hash>/out/`, not in `release/deps/` where
  `build-std-sysroot.sh` looks: copy them from there into `cross/rust/sysroot/lib/rustlib/aarch64-switch2-horizon/lib/`
  (all but the script's own `uam2rt_std` crate), then make the links to the host's toolchains as the script's end does.

The compiler must make what the PC's uam2 makes: `dkgl.cpp` checks that at each start (`compiler_self_test`: three of
the build's own shaders compiled on the console and compared byte for byte) and compiles nothing if they differ. Build
the PC's `uam2` and this library from the same commit.
