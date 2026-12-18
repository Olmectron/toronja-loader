# uam in 3ds-nx

[uam](https://github.com/devkitPro/uam) (commit 5a5afc2, devkitPro's deko3d shader compiler, by fincs; Mesa's GLSL front end and
nouveau's code generator), built into the deko3d build of 3ds-nx so the console compiles the shaders it meets while a game runs
(`port/switch/dkgl.cpp`'s compile thread), instead of only the PC (`tools/switch/dk_shaders.py`).

What differs from uam's own tree (its license asks altered sources to be marked as such):

- `source/main.cpp` (the command line) is left out; `source/uam_lib.cpp` is new: the compiler as a function.
- The files uam's build makes with bison, flex and Python are taken from Mesa 19.0.8's release (the Mesa uam is based on):
  `mesa-imported/glsl/glsl_parser.{cpp,h}`, `glsl_lexer.cpp`, `ir_expression_operation*.h` and
  `mesa-imported/glsl/glcpp/glcpp-parse.{c,h}`, `glcpp-lex.c`. Two changes made to them, as uam's grammar has them: the preprocessor
  defines `DEKO3D` (100), and the lexer compares with `INT64_MAX` where Mesa's says `LLONG_MAX`. uam's grammar also takes the
  `viewport_relative` layout qualifier (NV_viewport_array2); Mesa's generated parser doesn't, and 3ds-nx's shaders don't use it.
- `source/compiler_iface.cpp`: `DekoCompiler`'s destructor leaves Mesa's built-in functions and types in place when
  `g_uam_keep_frontend` is set (uam_lib.cpp sets it), instead of freeing them after every shader.
- `sources.txt` lists what `tools/switch/build_switch.py` compiles (from uam's meson files).

`LICENSE` is uam's (zlib-style for uam's own files, Mesa's licenses for `mesa-imported/`).
