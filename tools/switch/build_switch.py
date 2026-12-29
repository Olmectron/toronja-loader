"""The Switch build: a game's recompiled C, the runtime and port/switch, compiled with devkitA64 and libnx into an NRO for the
Homebrew Menu, plus the SD card's folders for the game's files.

The steps before it are the Wii U build's (tools/win/build3ds.py): extract the game, `gen` it to C, and preferably a PC `trial`, so
code the static analysis missed is in functions.txt (there's no compiling on the spot on a console).

    python tools/switch/build_switch.py <game folder> [--gen gen_abi|gen_safe] [--jobs N] [--sd <folder>] [--title "Name"] [--icon a.jpg]
                                        [--target switch|switch2] [--backend gl|deko3d|both|zink]

--target switch2 builds the same sources for the Switch 2 with ounce-devkit (https://github.com/ouncebrew/ounce-devkit: libounce in
libnx's place, OunceVK's OpenGL in switch-mesa's): <work>/switch2/<name>/<name>.nro, and on the card switch/3ds-nx/<name>-switch2.nro.
The Switch 2 has one OpenGL, Mesa's Zink over OunceVK's Vulkan (portlibs/switch2's libEGL.a is INPUT(-louncevk-gl): no nouveau driver,
and switch-mesa's goes through nvdrv, which a homebrew is refused there), and no deko3d (another GPU). So its one NRO holds both of its
renderers, the GPU through Zink and the runtime's software rasterizer, and the screen before the game chooses between them: --backend
gl, zink and both all build that NRO.

<game folder> is games/<name> (exheader.bin, code.bin, romfs.bin, exefs/, and the gen_* folder). Out: build_switch/<name>/<name>.nro,
and with --sd the card's layout: switch/3ds-nx/<name>.nro and 3ds-nx/games/<name>/ with the game's files (hard links where it can).

Needs devkitPro with devkitA64 and libnx (pacman: switch-dev). DEVKITPRO says where; C:/devkitPro is the default on Windows.
"""
import argparse
import concurrent.futures
import contextlib
import glob
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

if os.name == 'nt':
    import msvcrt
else:
    import fcntl

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import card_copy  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))).replace('\\', '/')
RT = ROOT + '/third_party/3dsrecomp/runtime'
PORT = ROOT + '/port'
WORK = (os.environ.get('THREEDS_NX_WORK') or ROOT + '/build_switch').replace('\\', '/')  # a short path keeps Windows under 260 characters


def devkitpro():
    d = os.environ.get('DEVKITPRO') or ('C:/devkitPro' if os.name == 'nt' else '/opt/devkitpro')
    if os.name == 'nt' and not os.path.isdir(d + '/devkitA64') and os.path.isdir('C:/devkitPro'):  # msys2's /opt/devkitpro from a Windows Python
        d = 'C:/devkitPro'
    return d.replace('\\', '/')


DKP = devkitpro()
EXE = '.exe' if os.name == 'nt' else ''
A64 = f'{DKP}/devkitA64/bin/aarch64-none-elf-'
LIBNX = f'{DKP}/libnx'
TOOLS = f'{DKP}/tools/bin/'
PORTLIBS = f'{DKP}/portlibs/switch'  # switch-mesa, switch-libdrm_nouveau, switch-glad: OpenGL for gl_backend.cpp

ARCH = ['-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft', '-fPIE']
DEFS = ['-D__SWITCH__'] + (['-DRECOMP_EMULATOR'] if os.environ.get('RECOMP_EMULATOR') == '1' else [])
LIBDIRS = [f'-L{PORTLIBS}/lib', f'-L{LIBNX}/lib']
TARGET = 'switch'
BACKEND = 'gl'
GL_LIBS = ['-lglad', '-lEGL', '-lglapi', '-ldrm_nouveau']  # Mesa (switch-mesa or OunceVK); with deko3d, none of them: port/switch/dkgl.cpp
# port/wiiu last, for shadergen.h alone: the fragment shaders' GLSL is the Wii U build's
INC = [f'-I{PORT}/switch', f'-I{PORT}', f'-I{RT}', f'-I{RT}/audio', f'-I{RT}/gpu', f'-I{RT}/services', '-isystem', f'{LIBNX}/include', '-isystem',
       f'{PORTLIBS}/include', f'-I{PORT}/wiiu']
# what the runtime leaves for upstream's macOS frontend, the Wii U's GX2 side, or measuring


def set_target(target):
    """switch: devkitPro's libnx and switch-mesa. switch2: ounce-devkit (github.com/ouncebrew/ounce-devkit), its libounce in libnx's place
    and OunceVK's OpenGL before switch-mesa's, as its switch2_rules has a Makefile do; the objects in a folder of their own."""
    global LIBNX, ARCH, DEFS, INC, LIBDIRS, TARGET, WORK
    if target == TARGET:
        return
    if target != 'switch2' or TARGET != 'switch':
        sys.exit('set_target: one target a run, switch (the default) or switch2')
    TARGET = target
    LIBNX = f'{DKP}/libounce'
    s2 = f'{DKP}/portlibs/switch2'
    if not os.path.exists(f'{LIBNX}/switch2_rules') or not os.path.isdir(s2):
        sys.exit(f'no Switch 2 devkit in {DKP} (libounce, portlibs/switch2): install ounce-devkit, https://github.com/ouncebrew/ounce-devkit '
                 "(sh install.sh in devkitPro's MSYS2 shell)")
    cpu = '-mcpu=cortex-a78c+crypto'
    for line in open(f'{LIBNX}/switch2_cpu.mk', errors='replace'):
        if line.startswith('SWITCH2_CPU') and ':=' in line:
            cpu = line.split(':=', 1)[1].strip()
    ARCH = cpu.split() + ['-mtp=soft', '-fPIE']
    DEFS = ['-D__SWITCH__', '-D__SWITCH2__']
    INC = [f'-I{PORT}/switch', f'-I{PORT}', f'-I{RT}', f'-I{RT}/audio', f'-I{RT}/gpu', f'-I{RT}/services', '-isystem', f'{s2}/include', '-isystem',
           f'{LIBNX}/include', '-isystem', f'{PORTLIBS}/include', f'-I{PORT}/wiiu']
    LIBDIRS = [f'-L{s2}/lib', f'-L{PORTLIBS}/lib', f'-L{LIBNX}/lib']
    WORK = WORK + '/switch2'


def set_backend(backend):
    """gl: OpenGL through Mesa. deko3d: the same gl_backend.cpp over port/switch/dkgl.cpp, which is its OpenGL on deko3d (-DDKGL), with
    the shaders compiled on the PC (tools/switch/dk_shaders.py); objects in a folder of their own, the NRO <name>-dk.nro on the card.
    Switch 2: gl only (zink is its other name there: OunceVK's OpenGL is Zink)."""
    global DEFS, GL_LIBS, BACKEND, WORK
    if TARGET == 'switch2' and backend == 'zink':
        backend = 'gl'
    if backend == BACKEND:
        return
    if backend == 'zink' and BACKEND == 'gl' and TARGET == 'switch':
        # OpenGL 4.5 by Mesa's Zink over NXVK, the Vulkan driver Toronja uses (github.com/PalindromicBreadLoaf/nxvk, built with its own
        # "make gl" in a container: the archives in NXVK_LIB, with libexpat from that container). gl_backend.cpp as it is, so the objects are
        # the gl build's: only the link differs (and the NRO, <name>.nro over the gl one: copy it away first)
        lib = os.environ.get('NXVK_LIB', ROOT + '/../nxvk-pkg/lib').replace('\\', '/')
        for a in ('libnvk_gl.a', 'libnvk.a', 'libnvk_support.a', 'libexpat.a'):
            if not os.path.exists(f'{lib}/{a}'):
                sys.exit(f'--backend zink: no {a} in {lib} (set NXVK_LIB)')
        BACKEND = backend
        GL_LIBS = ['-lglad', f'-L{lib}', '-Wl,--whole-archive', '-lnvk_gl', '-lnvk', '-Wl,--no-whole-archive', '-Wl,--start-group', '-lnvk_support', '-lnvk_compat',
                   '-lz', '-lexpat', '-lstdc++', '-Wl,--end-group', '-Wl,-u,vk_icdGetInstanceProcAddr', '-pthread']
        return
    if TARGET == 'switch2' and backend == 'deko3d':
        backend = 'drako3d'  # (the Switch 2's deko3d is drako3d: the same API for its own GPU)
    if (backend, TARGET) not in (('deko3d', 'switch'), ('drako3d', 'switch2')) or BACKEND != 'gl':
        sys.exit('set_backend: gl (the default), deko3d on the Switch, or drako3d on the Switch 2')
    BACKEND = backend
    # deko3d built here from third_party/deko3d (0.5.0 with SwitchWaker's two fixes: the blend's alpha destination factor, and the
    # command buffers' control memory lost at each clear), not devkitPro's libdeko3d.a; its header first, before libnx's copy.
    # The Switch 2's: third_party/drako3d, the same dkgl.cpp over it (dk_defs)
    DEFS = DEFS + dk_defs()
    GL_LIBS = []
    WORK = WORK + '/dk'


def dk_defs():
    """the defines of the deko3d renderer's files (gl_backend.cpp and dkgl.cpp with -DDKGL): deko3d's header on the Switch; on the
    Switch 2 drako3d's (third_party/drako3d: deko3d's API for the Switch 2's GPU, its compat/deko3d.h first), and -DDKGL_DRAKO"""
    if TARGET == 'switch2':
        return ['-DDKGL', '-DDKGL_DRAKO', f'-I{ROOT}/third_party/drako3d/compat', f'-I{ROOT}/third_party/drako3d/include'] + \
            (['-DDKGL_UAM2RT'] if uam2rt_object() else [])
    return ['-DDKGL', f'-I{ROOT}/third_party/deko3d/include']


def uam2rt_object():
    """The Switch 2's shader compiler for the console: uam2's runtime library with Mesa's GLSL compiler in it, as one object with only
    its own four functions showing (third_party/uam2rt/README-3ds-nx.md says how it is built). With it dkgl.cpp compiles on the console
    what the card doesn't have, as uam does on the Switch (-DDKGL_UAM2RT); a tree without it builds an NRO that leaves those to the PC.
    THREEDS_NX_UAM2RT: another object in its place, or 0 for none"""
    p = os.environ.get('THREEDS_NX_UAM2RT') or f'{ROOT}/third_party/uam2rt/uam2rt.o'
    return p.replace('\\', '/') if TARGET == 'switch2' and p != '0' and os.path.isfile(p) else None


def shader_tool():
    """tools/switch/dk_shaders.py, set for this build's console: uam and 3ds-nx/dksh on the Switch, uam2 and 3ds-nx/dksh2 on the Switch 2"""
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import dk_shaders
    dk_shaders.set_target(TARGET)
    return dk_shaders


def dk_backend():
    """the renderer over deko3d's API in this build: the BACKEND name the code checks for both consoles"""
    return BACKEND in ('deko3d', 'drako3d')


RUNTIME_SKIP = {'frontend.cpp', 'main.cpp', 'host_sdl.cpp', 'watch.cpp'}


# --universal: the NRO with no game inside, which loads a game's code from the card (port/switch/game_module.cpp, make_module.py). The
# files that differ from a game's build, in objects of their own; everything else is shared with it
UNIVERSAL = False
UNIVERSAL_FILES = {'fs.cpp', 'kernel.cpp', 'service.cpp', 'frontend_switch.cpp', 'game_module.cpp', 'prepare_game.cpp', 'games_menu.cpp', 'home_switch.cpp', 'fetch_switch.cpp', 'list_covers.cpp', 'launch_switch.cpp', 'usb_switch.cpp', 'core.cpp', 'profile.cpp', 'ro.cpp', 'ro_none.cpp'}


def universal_file(path):
    """whether a source is compiled its own way in that NRO (the translator, port/translator, and what reads
    the card's 3DS files, port/direct, are in no other)"""
    return os.path.basename(path) in UNIVERSAL_FILES or os.path.dirname(path).endswith(('/translator', '/direct'))


ONE = False  # --backend both on the Switch: one NRO with both renderers (one_nro_objects)


def renderer_id():
    """which renderer this build is, for the screen before the game (port/switch/launch_switch.cpp's k_renderers): its file alone gets
    it. The NRO with both says deko3d's (drako3d's on the Switch 2), the first chosen when the game has no choice saved"""
    return 'dk' if dk_backend() or ONE else 'gl'


def runtime_flags(game_name=None):
    """the runtime's compile line. Only frontend_switch.cpp takes the game's name: with it on every file, each game compiled the whole
    runtime again (250 files) instead of sharing it"""
    return ([A64 + 'g++' + EXE] + ARCH + DEFS + INC + [f'-I{filters_folder()}', '-std=gnu++20', '-O2', '-g0', '-w', '-ffunction-sections', '-fno-strict-aliasing',
                                                       '-include', f'{PORT}/switch/shim.h'] +
            ([f'-DRECOMP_GAME_NAME="{game_name}"', f'-DRECOMP_START_VIEW={1 if START_VIEW == "icon" else 0}'] +
             # (only when not the default, so the frontend's object of a build without it stays as it was)
             ([f'-DRECOMP_FAST_LOADS={FAST_LOADS}'] if FAST_LOADS else []) + ([f'-DRECOMP_FPS60={int(FPS60)}'] if FPS60 else []) +
             ([f'-DRECOMP_FSR={FSR}'] if FSR else []) if game_name else []))


# what the screen before the game shows until the player chooses (the in-game menu's Advanced): the game's 3D banner, or its icon
# (--start-view; port/switch/launch_switch.cpp). The card gets both either way.
START_VIEW = 'banner'
# how long the game's loads take until the player chooses (the start screen and the in-game menu's Advanced > Loads): 0 as on a 3DS,
# 1 twice as fast, 2 four times, 3 the fastest (--fast-loads; runtime/services/fs.cpp)
FAST_LOADS = 0
# the "60 fps" option of a game whose player never chose (--fps60; port/switch/launch_switch.cpp, gl_backend.cpp's fps60): a game at a
# steady 30 shown at 60, a frame halfway between each two of its own. Off unless asked for; the game's menus change it either way.
# 1 that; 2 also a game of 60 whose rate drops, the missing frames made from the two around each (one frame later all the time);
# 3 up to 120 frames a second, on a Switch 2 whose screen runs at 120 Hz
FPS60 = 0
def filters_folder():
    """where the picture filters' texts are as a header (port/filters)"""
    import filter_texts
    folder = (os.environ.get('THREEDS_NX_WORK') or ROOT + '/build_switch').replace('\\', '/') + '/filters'
    filter_texts.write(folder)
    return folder


# FSR 1 (AMD's) to enlarge the picture to the console's, until the player chooses (--fsr): 0 off, 1 on, 2 on and sharper, 3 the lighter one
FSR = 0


GAME_WORK = None  # where the game's code is compiled: the target's folder, the same for gl and deko3d (main sets it)
GAME_DEFS = None


def game_flags(gen_dir, opt):
    # as on the other hosts: floating point that matches a 3DS, and the lowering's casts
    return [A64 + 'gcc' + EXE] + ARCH + (GAME_DEFS or DEFS) + [opt, '-ffp-contract=off', '-fno-math-errno', '-fno-strict-aliasing', '-std=gnu11', '-w',
                                                f'-I{PORT}', f'-I{RT}', f'-I{gen_dir}']


def stamp(cmd):
    return hashlib.sha1('\0'.join(cmd).encode()).hexdigest()


_digests = {}


def digest(path):
    """a file's sha1, read once a run for each date it has"""
    st = os.stat(path)
    k = (path, st.st_mtime_ns, st.st_size)
    d = _digests.get(k)
    if d is None:
        with open(path, 'rb') as f:
            d = _digests[k] = hashlib.sha1(f.read()).hexdigest()
    return d


def read_deps(dep):
    text = open(dep, errors='replace').read().replace('\\\n', ' ')
    # (the target's own path has a colon on Windows, C:/...: what follows the first colon AND a space or a line's end are the files)
    return [d for d in re.split(r':(?=\s)', text, maxsplit=1)[-1].split() if d != '\\']


def note_sums(sums, deps, before):
    """obj.sums: the hash of each file the object was made from, for the ones not changed since `before` (a file saved during the
    compile is left out: its date alone then decides, and it is compiled again)"""
    out = {}
    for d in deps:
        try:
            if os.path.getmtime(d) <= before:
                out[d] = digest(d)
        except OSError:
            pass
    tmp = sums + '.new'
    with open(tmp, 'w') as f:
        f.write('\n'.join(f'{h} {d}' for d, h in out.items()))
    os.replace(tmp, sums)


JOBS = 0  # --jobs (main sets it)
_slots = threading.local()


@contextlib.contextmanager
def gcc_slot():
    """One of the PC's compile slots, shared by every build running at once (the window's queue, the Switch and Switch 2 queues side by
    side): as many gcc processes as the PC has threads (or --jobs, if more), not that many per build. Two builds of 8 jobs each ran 16
    gcc on 8 threads, each 360 to 700 MB (measured 2026-12-08: a 1.5 MB file of game code, cc1's peak working set) on a PC with 2 GB
    free, for no more throughput than 8. Slot i is a lock on file gcc-slot-<i>.lock, held through an open file each thread keeps
    (the system lets it go if the build dies)."""
    n = max(os.cpu_count() or 4, JOBS)
    files = getattr(_slots, 'files', None)
    if files is None:
        files = _slots.files = {}
    d = os.path.join(tempfile.gettempdir(), '3ds-nx-tools')
    while True:
        for i in range(n):
            f = files.get(i)
            if f is None:
                os.makedirs(d, exist_ok=True)
                f = files[i] = open(os.path.join(d, f'gcc-slot-{i}.lock'), 'a+b')
            try:
                if os.name == 'nt':
                    f.seek(0)
                    msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    fcntl.flock(f.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            except OSError:
                continue
            try:
                yield
            finally:
                try:
                    if os.name == 'nt':
                        f.seek(0)
                        msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
                    else:
                        fcntl.flock(f.fileno(), fcntl.LOCK_UN)
                except OSError:
                    pass
            return
        time.sleep(0.2)


def compile_one(src, obj, cmd, not_deps=()):
    """recompiles when the source, a header it read (the .d file) or the command line changed. not_deps: headers whose date doesn't
    count (lower case, forward slashes).
    A file dated after the object counts as changed only when its text did (obj.sums, the hash of each one the object was made
    from): a header written again as it was (the runtime's cpu.h, 2026-12-06, an edit undone) had every game compiled again, the
    largest for 42 minutes, eight games for three hours."""
    dep, key, sums = obj[:-2] + '.d', obj + '.cmd', obj + '.sums'
    cmd = cmd[:1] + [f'-ffile-prefix-map={ROOT}/='] + cmd[1:]  # (the messages that name a source file: not where it is on this PC)
    if src.endswith('.s'):  # assembly from the recompiler's AArch64 backend (RECOMP_A64): as writes the .d itself
        full = cmd + ['-Wa,--MD,' + dep, '-c', src, '-o', obj]
    else:
        full = cmd + ['-MMD', '-MF', dep, '-c', src, '-o', obj]
    if os.path.exists(obj) and os.path.exists(key) and open(key).read() == stamp(full) and os.path.exists(dep):
        t = os.path.getmtime(obj)
        deps = read_deps(dep)
        newer = [d for d in deps if d.replace('\\', '/').lower() not in not_deps and not (os.path.exists(d) and os.path.getmtime(d) <= t)]
        if not newer:
            if not os.path.exists(sums):  # (an object made before obj.sums: everything it read is older than it, so as it read it)
                note_sums(sums, deps, t)
            return None
        try:
            noted = dict(line.split(' ', 1)[::-1] for line in open(sums).read().splitlines() if ' ' in line)
        except OSError:
            noted = {}
        if all(os.path.exists(d) and noted.get(d) == digest(d) for d in newer):
            return None
    began = time.time()
    if os.path.exists(sums):
        os.remove(sums)
    with gcc_slot():
        r = subprocess.run(full, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        if r.returncode and 'out of memory' in r.stdout and '-O2' in full:
            # one giant function (data read as code: 15,000 lines of C in one game) took gcc past the PC's memory at -O2 every
            # time; -O1 needs far less (82 s, 2026-12-16). Stamped as the -O2 command, so the next build doesn't try again
            print(f'{os.path.basename(src)}: out of memory at -O2, compiled at -O1', flush=True)
            r = subprocess.run([('-O1' if a == '-O2' else a) for a in full], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               text=True, errors='replace')
    if r.returncode:
        return f'{os.path.basename(src)}:\n{r.stdout[-3000:]}'
    # the object is as old as its compile's start: a source saved while it compiled is newer than it, and is compiled again by the
    # next build (dated at its end, an object made of the text before the edit passed for current: one renderer's builds of a day
    # went out without that edit, 2026-12-05)
    os.utime(obj, (began, began))
    open(key, 'w').write(stamp(full))
    note_sums(sums, read_deps(dep), began)
    return None


def compile_all(items, jobs, what):
    print(f'{what}: {len(items)} files', flush=True)
    failed = []
    # (about a hundred progress lines a step, whatever its size: every 200 files, as before, was never for a game of 50 to 170 large
    # files, the longest step, and the window's bar sat at 0% through it)
    every = max(1, len(items) // 100)
    with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
        futs = {ex.submit(compile_one, *it): it for it in items}
        for i, f in enumerate(concurrent.futures.as_completed(futs), 1):
            err = f.result()
            if err:
                failed.append(err)
                print(err, flush=True)
            if i % every == 0 or i == len(items):
                print(f'  {i}/{len(items)}', flush=True)
    if failed:
        sys.exit(f'{what}: {len(failed)} files did not compile')


def obj_for(obj_dir, src, root):
    rel = os.path.relpath(src, root).replace('\\', '/')
    for prefix in ('third_party/3dsrecomp/runtime/', 'port/'):
        rel = rel[len(prefix):] if rel.startswith(prefix) else rel
    return f'{obj_dir}/' + rel.replace('/', '_') + '.o'


def write_fixed_shaders(out):
    """deko3d: the shaders every game needs (port/switch/dksh, tools/switch/dk_shaders.py fixed) as arrays in the NRO, where dkgl.cpp
    looks first: a card without them, or with another build's, still shows the screens. Rewritten only when they change."""
    # (the Switch 2's in port/switch/dksh2, compiled by uam2 for its GPU: dk_shaders.py --target switch2 fixed)
    sub = 'dksh2' if TARGET == 'switch2' else 'dksh'
    files = sorted(glob.glob(f'{PORT}/switch/{sub}/*.dksh'))
    if not files:
        sys.exit(f'no compiled shaders in {PORT}/switch/{sub}: run  python tools/switch/dk_shaders.py'
                 f'{" --target switch2" if TARGET == "switch2" else ""} fixed  first')
    lines = ['// made by tools/switch/build_switch.py from port/switch/dksh: the build\'s own shaders, compiled', '#include <cstddef>',
             'extern "C" {', 'struct DkglFixedShader { unsigned long long hash; int vertex; const unsigned char *data; unsigned size; };']
    table = []
    for i, f in enumerate(files):
        b = os.path.basename(f)
        data = open(f, 'rb').read()
        body = ','.join(str(x) for x in data)
        lines.append(f'alignas(256) static const unsigned char s{i}[] = {{{body}}};')
        table.append(f'    {{0x{b[2:18]}ull, {1 if b[0] == "v" else 0}, s{i}, {len(data)}u}},')
    lines += ['extern const DkglFixedShader dkgl_fixed_shaders[] = {'] + table + ['};',
              f'extern const unsigned dkgl_fixed_count = {len(files)};', '}', '']
    text = '\n'.join(lines)
    if not os.path.exists(out) or open(out, encoding='utf-8').read() != text:
        open(out, 'w', encoding='utf-8', newline='\n').write(text)
    return out


def build_kind(game_dir, name):
    """One line on what this build will do, before it starts (the window shows it, gui_core.BuildProgress): "build: first ..." for a game
    this work folder hasn't built yet (everything made, the longest), "build: again ..." for one it has (only what changed: shorter), with
    what made more of it go again: the game's code or the tool changed since that build."""
    # (by what is compiled, not the NRO: one deleted alone is made again in seconds from the objects still there)
    work = GAME_WORK or WORK
    objs = glob.glob(f'{work}/{name}/code/*.o')
    if not objs:
        print(f'build: first in {work}: the game is turned into C and compiled in full, with its shaders: the longest a build takes. '
              f'A later build of it in this folder only does what changed, and takes less.', flush=True)
        return
    nro = f'{work}/{name}/{name}.nro'
    when = os.path.getmtime(nro) if os.path.isfile(nro) else max(os.path.getmtime(o) for o in objs)
    import time as _time
    said = _time.strftime('%Y-%m-%d %H:%M', _time.localtime(when))
    why = []
    tool = [s for pat in (RT + '/*.cpp', RT + '/*.h', RT + '/*/*.cpp', RT + '/*/*.h', PORT + '/*.h', PORT + '/switch/*', PORT + '/wiiu/*')
            for s in glob.glob(pat)]
    if not glob.glob(f'{WORK}/rt/*.o'):
        why.append("the runtime's compiled files aren't in this folder: it is compiled in full")
    elif any(os.path.getmtime(s) > when for s in tool):
        why.append("the tool's runtime changed since then: its part is compiled again")
    if any(os.path.getmtime(s) > when for s in glob.glob(f'{ROOT}/third_party/3dsrecomp/tools/recomp/*.py')):
        why.append("the recompiler changed since then: the game is turned into C again, and only the files that came out different are "
                   "compiled again")
    elif any(os.path.isfile(f) and os.path.getmtime(f) > when for f in (f'{game_dir}/functions.txt', f'{game_dir}/code.bin')):
        why.append("the game's code or its list of functions changed since then: what that touches is made again")
    print(f'build: again (built in {work} on {said}): only what changed is compiled, so it takes less than the first time'
          + ('; ' + '; '.join(why) if why else ''), flush=True)


def aac_decoder():
    """FFmpeg's AAC decoder from devkitPro's switch-ffmpeg (pacman -S switch-ffmpeg), when it's there: the DSP firmware's AAC decoder
    (runtime/audio/dsp_core.cpp, pipe 3) is then port/aac/aac_ffmpeg.cpp, and games that speak through it (a role-playing game's voices
    are AAC) have their sound. Without it those sounds are silence, as before. Only its AAC decoder is linked (ff_aac_decoder, not
    FFmpeg's list of every codec). True when the library has it."""
    lib = f'{PORTLIBS}/lib/libavcodec.a'  # (the same library on the Switch 2: plain AArch64 code over newlib)
    if not os.path.isfile(lib) or not os.path.isfile(f'{PORTLIBS}/lib/libavutil.a'):
        return False
    r = subprocess.run([A64 + 'nm' + EXE, '-g', '--defined-only', lib], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, errors='replace')
    return any(l.split()[-1:] == ['ff_aac_decoder'] for l in r.stdout.splitlines())


def build_runtime(name, jobs):
    obj_dir = f'{WORK}/rt'
    os.makedirs(obj_dir, exist_ok=True)
    flags = runtime_flags()
    sources = []
    for pat in (RT + '/*.cpp', RT + '/services/*.cpp', RT + '/gpu/*.cpp', RT + '/audio/*.cpp', PORT + '/switch/*.cpp') + \
            ((PORT + '/translator/*.cpp', PORT + '/direct/*.cpp') if UNIVERSAL else ()):
        sources += [s.replace('\\', '/') for s in sorted(glob.glob(pat)) if os.path.basename(s) not in RUNTIME_SKIP]
    if UNIVERSAL:  # a USB drive's files (usb_switch.cpp): the Switch 2's reader, or libusbhsfs
        pats = ('/switch/usb/*.c', '/switch/usb/fatfs/*.c') if TARGET == 'switch2' else ()
        uhs = f'{ROOT}/third_party/libusbhsfs'.replace('\\', '/')
        for pat in [PORT + p for p in pats] or [f'{uhs}/source/*.c', f'{uhs}/source/fatfs/*.c', f'{uhs}/source/sxos/*.c']:
            sources += [s.replace('\\', '/') for s in sorted(glob.glob(pat))]
    sources += [PORT + '/wiiu/shadergen.cpp', PORT + '/wiiu/shaderkeys.cpp']  # the fragment shaders' GLSL (gl_backend.cpp)
    if dk_backend():
        sources.append(write_fixed_shaders(f'{obj_dir}/dk_fixed_shaders.cpp'))
    aac = aac_decoder()
    if aac:
        sources.append(PORT + '/aac/aac_ffmpeg.cpp')
    else:
        print("  (no AAC decoder: devkitPro's switch-ffmpeg isn't installed, so sounds a game plays as AAC, such as some games' voices, "
              'are silent. pacman -S switch-ffmpeg adds it)', flush=True)
    # the frontend is the one file that knows the game's name; the rest is shared by every game
    items = []
    for s in sources:
        o = obj_for(obj_dir, s, ROOT)
        f = flags
        if s.endswith('.c') and ('/switch/usb/' in s or '/libusbhsfs/' in s):
            o = obj_for(f'{WORK}/usb', s, ROOT)
            os.makedirs(os.path.dirname(o), exist_ok=True)
            libnx = [x for x in INC if x.endswith('/include') or x == '-isystem']
            f = [A64 + 'gcc' + EXE] + ARCH + ['-O2', '-w', '-ffunction-sections', '-fdata-sections', '-D__SWITCH__'] + (
                ['-std=gnu11', f'-I{PORT}/switch/usb'] if TARGET == 'switch2' else
                ['-std=c23', '-D_GNU_SOURCE', '-DLIB_TITLE="libusbhsfs"', '-DBUILD_TIMESTAMP="3ds-nx"', f'-I{uhs}/include']) + libnx
        elif os.path.basename(s) == 'frontend_switch.cpp':
            o = f'{WORK}/{name}/frontend_switch.o'
            os.makedirs(os.path.dirname(o), exist_ok=True)
            f = runtime_flags(name)
        elif os.path.basename(s) == 'aac_ffmpeg.cpp':
            f = flags + ['-DAAC_FF_DIRECT']
        elif UNIVERSAL and universal_file(s) and os.path.basename(s) != 'launch_switch.cpp':
            o = obj_for(f'{WORK}/{name}', s, ROOT)
        elif os.path.basename(s) == 'launch_switch.cpp':  # (its objects are each backend's own already: WORK is)
            f = flags + [f'-DRENDERER_ID="{renderer_id()}"'] + (['-DRENDERER_BOTH'] if ONE else [])
            o = obj_for(f'{WORK}/{name}', s, ROOT) if UNIVERSAL else o
        if UNIVERSAL and universal_file(s):
            import make_module
            f = f + ([f'-I{uhs}/include'] if os.path.basename(s) == 'usb_switch.cpp' else []) + ['-DRECOMP_UNIVERSAL', '-DRECOMP_MODULES', f'-DRECOMP_INTERFACE_HASH=0x{make_module.interface_hash():08x}u']
        items.append((s, o, f))
    if BACKEND == 'deko3d':  # uam, the deko3d shader compiler, built in: dkgl.cpp compiles on the console what the card doesn't have
        items += uam_items(f'{WORK}/uam')
        items += deko3d_items(f'{WORK}/deko3d')
    elif BACKEND == 'drako3d':  # (and uam2's runtime library, its compiler on the console, when the tree has it: uam2rt_object)
        items += drako3d_items(f'{WORK}/drako3d')
    compile_all(items, jobs, 'runtime')
    return [o for _, o, _ in items] + ([uam2rt_object()] if BACKEND == 'drako3d' and uam2rt_object() else [])


DK_OWN = ('nx_banner_dk_open', 'nx_banner_dk_model', 'nx_banner_dk_frame', 'nx_banner_dk_close')  # banner_dk.cpp's, called by launch_switch.cpp
DK_COMPILER = ('uam_compile_mem',)  # dkgl.cpp's: the DS's presenter compiles the player's filters with it (present_dk.cpp, a weak reference)


def one_nro_objects(objs, jobs):
    """--backend both on the Switch: the deko3d renderer added to the OpenGL build's objects, so one NRO has both and the screen before
    the game chooses (launch_switch.cpp, RENDERER_BOTH). Only gl_backend.cpp and dkgl.cpp differ between the two builds (-DDKGL), so:
    - deko3d's gl_backend.cpp, dkgl.cpp, its fixed shaders, uam and deko3d (the deko3d build's own objects, <work>/dk) are linked into
      one object (ld -r) where everything but gl_backend.cpp's own functions and variables is made local: its glad pointers and EGL
      calls, uam's Mesa and the C++ templates stay its own, apart from Mesa's in the OpenGL half;
    - gl_backend.cpp's functions, in both builds, are renamed __gl_<name> and __dk_<name>, and <name> itself is a thunk
      (renderer_thunks.S) that jumps to one or the other by nx_renderer_dk; its variables are the OpenGL build's, shared by both (the
      deko3d build's are made weak). Nothing else in the runtime calls OpenGL or EGL (checked here: every other object's undefined
      symbols). Returns the objects to link, the OpenGL gl_backend.cpp's replaced."""
    global DEFS
    one = f'{WORK}/one'
    os.makedirs(one, exist_ok=True)
    saved = DEFS
    DEFS = DEFS + dk_defs()
    try:
        flags = runtime_flags()
    finally:
        DEFS = saved
    dk_rt = f'{WORK}/dk/rt'
    os.makedirs(dk_rt, exist_ok=True)
    # (banner_dk.cpp: the start screen drawn by the GPU, a part of the deko3d half with functions of its own, kept global below)
    # (the Switch 2's start screen stays the OpenGL build's, banner_gl.cpp: its own EGL context, made and destroyed before the game's
    # renderer, drako3d's or Zink's, takes the window; banner_dk.cpp would define the same four functions)
    own = DK_OWN if TARGET != 'switch2' else ()
    names = ('gl_backend.cpp', 'dkgl.cpp') + (('banner_dk.cpp',) if own else ())
    items = [(f'{PORT}/switch/{f}', obj_for(dk_rt, f'{PORT}/switch/{f}', ROOT), flags) for f in names]
    items.append((write_fixed_shaders(f'{dk_rt}/dk_fixed_shaders.cpp'), f'{dk_rt}/dk_fixed_shaders.cpp.o', flags))
    if TARGET == 'switch2':
        items += drako3d_items(f'{WORK}/dk/drako3d')
    else:
        items += uam_items(f'{WORK}/dk/uam') + deko3d_items(f'{WORK}/dk/deko3d')
    compile_all(items, jobs, f'{"drako3d" if TARGET == "switch2" else "deko3d"} renderer (for the NRO with both)')
    dk_objs = [o for _, o, _ in items] + ([uam2rt_object()] if uam2rt_object() else [])
    gl_obj = next(o for o in objs if o.endswith('/switch_gl_backend.cpp.o'))
    dk_gl = dk_objs[0]

    def run(cmd):
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        if r.returncode:
            sys.exit(f'{os.path.basename(cmd[0])} failed:\n' + r.stdout[-3000:])
        return r.stdout

    def exported(obj):  # gl_backend.cpp's own: global, defined, not weak. {name: 'T'|'B'|'D'|...}
        out = {}
        for line in run([A64 + 'nm' + EXE, '-g', '--defined-only', obj]).splitlines():
            parts = line.split()
            if len(parts) == 3 and parts[1] not in 'WVwvu':
                out[parts[2]] = parts[1]
        return out
    gl_syms, dk_syms = exported(gl_obj), exported(dk_gl)
    if set(gl_syms) != set(dk_syms):
        sys.exit('the two builds of gl_backend.cpp export different symbols: ' + ' '.join(sorted(set(gl_syms) ^ set(dk_syms))[:10]))
    # The headers' inline variables (runtime/trace.h's switch, output_size.h's display size): one of each for the whole NRO. Made local with
    # the rest, the deko3d half had its own, and what it marked in the trace went nowhere: no shader, no wait for the GPU in any late frame.
    inline = sorted({p[2] for o in dk_objs[:len(names)] for p in map(str.split, run([A64 + 'nm' + EXE, '-g', '--defined-only', o]).splitlines())
                     if len(p) == 3 and p[1] == 'V' and p[2].startswith('_ZN') and not p[2].startswith('_ZNSt')})
    funcs = sorted(n for n, t in gl_syms.items() if t in 'Tt')
    data = sorted(n for n, t in gl_syms.items() if t not in 'Tt')
    # nothing but gl_backend.cpp may call OpenGL or EGL itself: in the NRO with both, such a call would always reach Mesa's
    for o in objs:
        if o == gl_obj or (TARGET == 'switch2' and o.endswith('/switch_banner_gl.cpp.o')):  # (banner_gl.cpp: above)
            continue
        for line in run([A64 + 'nm' + EXE, '-u', o]).splitlines():
            n = line.split()[-1] if line.split() else ''
            if n.startswith(('glad_', 'egl', 'gladLoad')):
                sys.exit(f'{os.path.basename(o)} calls {n} itself: the NRO with both renderers needs every OpenGL call in gl_backend.cpp')
    newest = max(os.path.getmtime(o) for o in dk_objs + [gl_obj])
    part, gl_new, thunks_s, thunks_o = f'{one}/dk_part.o', f'{one}/gl_backend_gl.o', f'{one}/renderer_thunks.S', f'{one}/renderer_thunks.o'
    key = stamp(dk_objs + [gl_obj] + funcs + data + inline + list(own + DK_COMPILER))
    if not (os.path.exists(thunks_o) and os.path.exists(thunks_o + '.cmd') and open(thunks_o + '.cmd').read() == key
            and os.path.getmtime(thunks_o) >= newest):
        if os.path.exists(thunks_o + '.cmd'):
            os.remove(thunks_o + '.cmd')
        with open(f'{one}/dk_objs.rsp', 'w', newline='\n') as f:
            f.write('\n'.join('"' + o + '"' for o in dk_objs))
        # (--force-group-allocation: no COMDAT groups left in it. uam's Mesa and the C++ templates are in groups named as Mesa's own are
        # in the OpenGL half, and the final link kept only one of each name: Mesa's vtables went with the deko3d half's, made local)
        run([A64 + 'ld' + EXE, '-r', '--force-group-allocation', '-o', f'{one}/dk_whole.o', f'@{one}/dk_objs.rsp'])
        with open(f'{one}/dk_rename.txt', 'w', newline='\n') as f:
            f.write(''.join(f'{n} __dk_{n}\n' for n in funcs))
        with open(f'{one}/dk_keep.txt', 'w', newline='\n') as f:
            f.write(''.join(f'__dk_{n}\n' for n in funcs) + ''.join(f'{n}\n' for n in data + inline) + ''.join(f'{n}\n' for n in own + DK_COMPILER))
        with open(f'{one}/gl_rename.txt', 'w', newline='\n') as f:
            f.write(''.join(f'{n} __gl_{n}\n' for n in funcs))
        oc = A64 + 'objcopy' + EXE
        run([oc, f'--redefine-syms={one}/dk_rename.txt', f'{one}/dk_whole.o', f'{one}/dk_renamed.o'])
        run([oc, f'--keep-global-symbols={one}/dk_keep.txt'] + [f'--weaken-symbol={n}' for n in data] + [f'{one}/dk_renamed.o', part])
        run([oc, f'--redefine-syms={one}/gl_rename.txt', gl_obj, gl_new])
        lines = ['// made by tools/switch/build_switch.py (one_nro_objects): gl_backend.cpp\'s functions, each to the renderer chosen',
                 '    .section .data.nx_renderer_dk, "aw", %progbits', '    .global nx_renderer_dk', '    .type nx_renderer_dk, %object',
                 'nx_renderer_dk:', '    .byte 1', '    .size nx_renderer_dk, 1']
        for i, n in enumerate(funcs):
            lines += [f'    .section .text.nx_thunk_{i}, "ax", %progbits', '    .balign 4', f'    .global "{n}"', f'    .type "{n}", %function',
                      f'"{n}":', '    adrp x16, nx_renderer_dk', '    ldrb w16, [x16, :lo12:nx_renderer_dk]', f'    cbz w16, 1f',
                      f'    b "__dk_{n}"', f'1:  b "__gl_{n}"', f'    .size "{n}", . - "{n}"']
        open(thunks_s, 'w', newline='\n').write('\n'.join(lines) + '\n')
        run([A64 + 'gcc' + EXE] + ARCH + ['-c', thunks_s, '-o', thunks_o])
        open(thunks_o + '.cmd', 'w').write(key)
    print(f'{"drako3d" if TARGET == "switch2" else "deko3d"} renderer added: {len(funcs)} functions through thunks, {len(data) + len(inline)} variables shared', flush=True)
    return [gl_new if o == gl_obj else o for o in objs] + [part, thunks_o]


def ds_part(jobs):
    """The DS's side of the NRO with no game inside: port/ds whole (its processors, its translator, its picture over deko3d or drako3d
    and its sound), linked into one object (ld -r) where everything but ds_play is made local. port/switch/frontend_switch.cpp calls that
    when the file chosen is a DS game's, before anything of the 3DS's runtime starts; nothing of either side can be taken for the other's,
    not even the C++ templates or the GPU library both have."""
    import build_ds as ds, filter_texts
    base, work = f'{PORT}/ds', f'{WORK}/ds'
    os.makedirs(work, exist_ok=True)
    ds.TARGET = TARGET
    inc = ['-DDS_DRAKO', f'-I{ROOT}/third_party/drako3d/compat', f'-I{ROOT}/third_party/drako3d/include'] if TARGET == 'switch2' else []
    system = [a for d in ([f'{DKP}/portlibs/switch2/include'] if TARGET == 'switch2' else []) + [f'{LIBNX}/include'] for a in ('-isystem', d)]
    flags = ARCH + ['-D__SWITCH__'] + (['-D__SWITCH2__'] if TARGET == 'switch2' else []) + inc + system + [
        '-O2', '-g0', '-w', '-ffunction-sections', '-fno-strict-aliasing', f'-I{work}']
    filter_texts.write(work)
    srcs = sorted(glob.glob(f'{base}/*.cpp')) + [f'{base}/switch/{f}.cpp' for f in ('main', 'present_dk', 'audio', 'overlay')] + [f'{PORT}/switch/picture.cpp']
    cxx = [A64 + 'g++' + EXE, '-std=gnu++17'] + flags + ['-DDS_UNIVERSAL', '-DDS_JIT', '-DDS_LIBRARY']
    items = [(s.replace('\\', '/'), f'{work}/' + os.path.relpath(s, base).replace('\\', '_').replace('/', '_') + '.o', cxx) for s in srcs]
    items += [(s.replace('\\', '/'), f'{work}/' + os.path.basename(s) + '_2.o', cxx + ds.SECOND) for s in sorted(glob.glob(f'{base}/*.cpp'))]
    items.append((ds.shaders(work), f'{work}/ds_shaders.c.o', [A64 + 'gcc' + EXE, '-std=gnu11'] + flags))
    return apart(work, 'ds', items, jobs)


def gba_part(jobs):
    """The same for the Game Boy, Color and Advance: port/gba whole, where everything but gba_play and what opening.h has is made local"""
    import build_ds as ds, filter_texts, gba_files
    work = f'{WORK}/gba'
    os.makedirs(work, exist_ok=True)
    ds.TARGET = TARGET
    inc = ['-DGBX_DRAKO', f'-I{ROOT}/third_party/drako3d/compat', f'-I{ROOT}/third_party/drako3d/include'] if TARGET == 'switch2' else []
    system = [a for d in ([f'{DKP}/portlibs/switch2/include'] if TARGET == 'switch2' else []) + [f'{LIBNX}/include'] for a in ('-isystem', d)]
    flags = ARCH + ['-D__SWITCH__'] + (['-D__SWITCH2__'] if TARGET == 'switch2' else []) + inc + system + [
        '-O2', '-g0', '-w', '-ffunction-sections', '-fno-strict-aliasing', f'-I{work}']
    filter_texts.write(work)
    items = [(s, f'{work}/' + os.path.relpath(s, PORT).replace('\\', '_').replace('/', '_') + '.o', [A64 + 'g++' + EXE, '-std=gnu++20'] + flags + own)
             for s, own in gba_files.sources()]
    items.append((gba_files.shaders(work), f'{work}/gbx_shaders.c.o', [A64 + 'gcc' + EXE, '-std=gnu11'] + flags))
    return apart(work, 'gba', items, jobs, ['gba_opening', 'gba_archive'])


def apart(work, name, items, jobs, more=()):
    """These sources and a copy of the GPU's library of their own as one object, <name>_part.o, where everything but <name>_play (and `more`) is
    local"""
    # (third_party's, never devkitPro's libdeko3d.a: that one writes a texture 8 rows tall, a text box's border, where the GPU doesn't read it.
    # The 3DS's own objects of it, used again)
    if TARGET == 'switch2':
        items = items + drako3d_items(f'{WORK}/{"drako3d" if BACKEND == "drako3d" else "dk/drako3d"}')
    else:
        items = items + deko3d_items(f'{WORK}/{"deko3d" if BACKEND == "deko3d" else "dk/deko3d"}')
    compile_all(items, jobs, name.upper())
    objs, part = [o for _, o, _ in items], f'{work}/{name}_part.o'
    key = stamp(objs + list(more))
    if not (os.path.exists(part) and os.path.exists(part + '.cmd') and open(part + '.cmd').read() == key
            and os.path.getmtime(part) >= max(os.path.getmtime(o) for o in objs)):
        open(f'{work}/objs.rsp', 'w', newline='\n').write('\n'.join('"' + o + '"' for o in objs))
        for cmd in ([A64 + 'ld' + EXE, '-r', '--force-group-allocation', '-o', f'{work}/{name}_whole.o', f'@{work}/objs.rsp'],
                    [A64 + 'objcopy' + EXE] + [f'--keep-global-symbol={s}' for s in (f'{name}_play', *more)] + [f'{work}/{name}_whole.o', part]):
            r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
            if r.returncode:
                sys.exit(f'{os.path.basename(cmd[0])} failed:\n' + r.stdout[-3000:])
        open(part + '.cmd', 'w').write(key)
    return part


def deko3d_items(obj_dir):
    """third_party/deko3d's sources with its CMakeLists.txt's flags. Its debug build (DEBUG: every call checked, what's wrong with one said
    through the debug callback, dkgl.cpp's dk_error) unless DK_RELEASE=1, as with devkitPro's libdeko3dd.a before"""
    base = f'{ROOT}/third_party/deko3d'
    os.makedirs(obj_dir, exist_ok=True)
    variant = ['-DNDEBUG=1'] if os.environ.get('DK_RELEASE') == '1' else ['-DDEBUG=1']
    cmd = [A64 + 'g++' + EXE] + ARCH + ['-O2', '-g0', '-w', '-ffunction-sections', '-fno-rtti', '-fno-exceptions', '-std=gnu++17', '-D__DK_INTERNAL__',
                                        '-D__SWITCH__', f'-I{base}/include', f'-I{base}/generated', f'-I{base}/source', f'-I{base}/source/maxwell',
                                        f'-I{LIBNX}/include'] + variant
    srcs = sorted(glob.glob(f'{base}/source/*.cpp') + glob.glob(f'{base}/source/maxwell/*.cpp'), key=windows_order)
    return [(s.replace('\\', '/'), f'{obj_dir}/' + os.path.relpath(s, base).replace('\\', '_').replace('/', '_') + '.o', cmd) for s in srcs]


def windows_order(path):
    """A sort key that puts paths in the order Windows has always linked them in, on every system: Windows' glob gives
    "<folder>\\<name>" for "<folder>/*.cpp", and a backslash sorts after a slash, so source/maxwell's files came before source/'s.
    Sorted plainly elsewhere, the objects went in another order and the NRO's code was laid out differently."""
    d, _, name = path.replace('\\', '/').rpartition('/')
    return d + '\\' + name


def drako3d_items(obj_dir):
    """third_party/drako3d's sources for the Switch 2 (its Makefile's GPU_ARCH=ampere: source/ampere's files in place of source/maxwell's
    and source/'s of the same name, -DDK_GPU_AMPERE=1, libounce's headers). Its generated/ headers are made with drakotools (README-3ds-nx.md). Debug
    build unless DK_RELEASE=1, as deko3d_items"""
    base = f'{ROOT}/third_party/drako3d'
    os.makedirs(obj_dir, exist_ok=True)
    variant = ['-DNDEBUG=1'] if os.environ.get('DK_RELEASE') == '1' else ['-DDEBUG=1']
    cmd = [A64 + 'g++' + EXE] + ARCH + ['-O2', '-g0', '-w', '-ffunction-sections', '-fno-rtti', '-fno-exceptions', '-std=gnu++17', '-D__DK_INTERNAL__',
                                        '-D__SWITCH__', '-DDK_GPU_AMPERE=1', f'-I{base}/include', f'-I{base}/source/ampere', f'-I{base}/source/maxwell',
                                        f'-I{base}/source', f'-I{base}/generated', f'-I{LIBNX}/include'] + variant
    # (each name once, the first of source/ampere, source/maxwell, source: the Makefile's VPATH order)
    srcs, seen = [], set()
    for d in ('source/ampere', 'source/maxwell', 'source'):
        for p in sorted(glob.glob(f'{base}/{d}/*.cpp')):
            if os.path.basename(p) not in seen:
                seen.add(os.path.basename(p))
                srcs.append(p)
    srcs.sort(key=windows_order)
    return [(s.replace('\\', '/'), f'{obj_dir}/' + os.path.relpath(s, base).replace('\\', '_').replace('/', '_') + '.o', cmd) for s in srcs]


def uam_items(obj_dir):
    """third_party/uam's sources (its sources.txt), with the flags its own release build has: C99 and C++ with RTTI (nouveau's code
    generator uses typeid), NDEBUG (its debug printing needs files uam leaves out), signed char as on the PC (x86), where uam is made and checked"""
    base = f'{ROOT}/third_party/uam'
    os.makedirs(obj_dir, exist_ok=True)
    lines = [l.strip() for l in open(f'{base}/sources.txt') if l.strip() and not l.startswith('#')]
    incs = [f'-I{base}/{l[2:]}' for l in lines if l.startswith('-I')] + [f'-I{base}/source']
    common = ARCH + ['-O2', '-g0', '-w', '-ffunction-sections', '-fsigned-char', '-D__SWITCH__', '-DNDEBUG', '-DDESKTOP', '-D_USE_MATH_DEFINES',
                     '-D_GNU_SOURCE', '-DHAVE_POSIX_MEMALIGN', '-DPACKAGE_STRING="uam 1.1.0"', f'-I{LIBNX}/include'] + incs
    items = []
    for s in [l for l in lines if not l.startswith('-I')] + ['source/uam_lib.cpp']:
        cpp = s.endswith('.cpp')
        cmd = [A64 + ('g++' if cpp else 'gcc') + EXE, '-std=gnu++17' if cpp else '-std=gnu99'] + common
        items.append((f'{base}/{s}', f'{obj_dir}/' + s.replace('/', '_') + '.o', cmd))
    return items


def build_game(name, gen_dir, jobs, opt):
    obj_dir = f'{GAME_WORK or WORK}/{name}/code'
    os.makedirs(obj_dir, exist_ok=True)
    flags = game_flags(gen_dir, opt)
    # guest.h has a prototype for every function of the game and nothing else, so its date changes whenever one function appears or
    # goes; a file is compiled again when its own text changes, which it does when a function it names appears or goes. Counting
    # guest.h's date compiled the whole game again each time (the largest: 557 files, 35 minutes, for 66 that had changed). The code
    # files no longer read it (gen.py's code_head); objects made when they did still name it in their .d, and table.c reads it, but
    # names every function itself.
    guest_h = (f'{gen_dir}/guest.h'.replace('\\', '/').lower(),)
    items = [(c.replace('\\', '/'), f'{obj_dir}/{os.path.basename(c)[:-2]}.o', flags, guest_h) for c in sorted(glob.glob(gen_dir + '/*.c'))]
    # the functions the recompiler's AArch64 backend wrote as assembly (RECOMP_A64=1): code_NNN.s beside code_NNN.c, assembled by as
    asm = [A64 + 'gcc' + EXE] + ARCH
    items += [(c.replace('\\', '/'), f'{obj_dir}/{os.path.basename(c)[:-2]}_s.o', asm, ()) for c in sorted(glob.glob(gen_dir + '/*.s'))]
    if not items:
        sys.exit(f'no C in {gen_dir}: run  python tools/win/build3ds.py gen <game>  first')
    wanted = {it[1] for it in items}
    for o in glob.glob(obj_dir + '/*.o'):  # a new generation can come in fewer files
        if o.replace('\\', '/') not in wanted:
            os.remove(o)

    # The longest first, by each file's last compile (its object is dated at the compile's start, obj.sums at its end; a file with no
    # object yet first of all), so the slowest don't start last with the other cores idle. The files are all about 1.5 MB, but one
    # takes 3 to 220 s in a build (one game, 2026-12-08: code_039 34 s on its own, its functions of 50 to 66 KB): their size says
    # nothing. From the day's measured times, a game's compile in this order: 863 -> 831 s, its Switch 2 build 453 -> 435 s,
    # another game 134 -> 127 s; the others within a few seconds. Only the order changes: the link takes the objects by name, as before.
    def last_took(it):
        try:
            return os.path.getmtime(it[1] + '.sums') - os.path.getmtime(it[1])
        except OSError:
            return float('inf')
    compile_all(sorted(items, key=last_took, reverse=True), jobs, 'game code')
    return sorted(wanted)


def link_inputs(cmd, objs):
    """what a link is made of besides what its objects hold: the command, the objects' names, and the compiler, the libraries and the
    specs file the command names, each by size and date"""
    files = [cmd[0]] + [a.split('=', 1)[1] for a in cmd if a.startswith('-specs=')]
    dirs = [a[2:] for a in cmd if a.startswith('-L')]
    for a in cmd:
        if a.startswith('-l'):
            files += [p for p in (f'{d}/lib{a[2:]}.a' for d in dirs) if os.path.exists(p)][:1]
    return stamp(cmd + objs + [f'{f} {os.path.getsize(f)} {os.path.getmtime(f)}' for f in files])


def link(name, objs):
    out = f'{WORK}/{name}'
    elf = f'{out}/{name}.elf'
    rsp = f'{out}/link.rsp'
    aac = ['-lavcodec', '-lavutil'] if any(o.endswith('aac_ffmpeg.cpp.o') for o in objs) else []
    # (port/switch/leave_switch.cpp: the calls a thread waits in, so the program can end them all and give the process back)
    wraps = [f'-Wl,--wrap={f}' for f in ('threadCreate', 'threadClose', 'condvarWaitTimeout', 'svcSleepThread', 'svcWaitSynchronization', '__nx_exit', 'viOpenDisplay')]
    cmd = [A64 + 'g++' + EXE, f'-specs={LIBNX}/switch.specs', '-g0'] + ARCH + wraps + ['-Wl,--gc-sections', f'@{rsp}'] + LIBDIRS + GL_LIBS + aac + (['-lz'] if UNIVERSAL else []) + (['-lkaihen'] if TARGET == 'switch2' else []) + [
                                                                           '-lnx', '-lm',
                                                                           f'-Wl,-Map,{out}/{name}.map', '-o', elf]
    # Nothing to link when the last link was of these objects, with this command and these libraries, and no object was compiled
    # since (compile_one dates an object at its compile's start, so one made after the ELF is newer than it). A build that changed
    # nothing then leaves the ELF and the NRO as they are, and nothing goes to the card again.
    key = link_inputs(cmd, objs)
    if os.path.exists(elf) and os.path.exists(elf + '.cmd') and open(elf + '.cmd').read() == key:
        t = os.path.getmtime(elf)
        if all(os.path.getmtime(o) <= t for o in objs):
            return elf
    if os.path.exists(elf + '.cmd'):  # (a link that fails or is stopped halfway leaves no ELF that passes for the last one)
        os.remove(elf + '.cmd')
    open(rsp, 'w', newline='\n').write('\n'.join('"' + o + '"' for o in objs))
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if r.returncode:
        undefined = sorted({l.strip() for l in r.stdout.splitlines() if 'undefined reference' in l})
        sys.exit('the link failed:\n' + '\n'.join(undefined[:40] or r.stdout.splitlines()[-40:]))
    open(elf + '.cmd', 'w').write(key)
    return elf


def smdh_title(game_dir):
    """the English short title from the game's icon (exefs/icon.bin), for the Homebrew Menu"""
    p = f'{game_dir}/exefs/icon.bin'
    if not os.path.exists(p):
        p = f'{game_dir}/icon.bin'  # tools/extract_game.py leaves it beside code.bin
    try:
        d = open(p, 'rb').read()
        if d[:4] == b'SMDH':
            t = d[8 + 0x200 * 1:8 + 0x200 * 1 + 0x80].decode('utf-16-le').split('\0')[0]  # titles[1] is English
            return t.strip() or None
    except OSError:
        pass
    return None


def game_icon(game_dir, out_jpg):
    """the Homebrew Menu's 256x256 JPEG from the game's own 48x48 SMDH icon: 5x (nearest, as the pixel art it is) on its corner colour"""
    smdh = next((p for p in (f'{game_dir}/exefs/icon.bin', f'{game_dir}/icon.bin') if os.path.isfile(p)), None)
    if not smdh:
        return None
    try:
        from PIL import Image
        sys.path.insert(0, ROOT + '/tools')
        import make_game_title
        px = make_game_title.icon_pixels(smdh)
    except Exception as e:  # no PIL: libnx's default icon
        print(f'no icon from the game ({e})', flush=True)
        return None
    small = Image.new('RGB', (48, 48))
    small.putdata([px[y][x] for y in range(48) for x in range(48)])
    big = small.resize((240, 240), Image.NEAREST)
    canvas = Image.new('RGB', (256, 256), px[0][0])
    canvas.paste(big, (8, 8))
    canvas.save(out_jpg, 'JPEG', quality=95)
    return out_jpg


def game_names(game_dir):
    """the game's long name and publisher (SMDH), for the Homebrew Menu"""
    smdh = next((p for p in (f'{game_dir}/exefs/icon.bin', f'{game_dir}/icon.bin') if os.path.isfile(p)), None)
    if not smdh:
        return '', ''
    sys.path.insert(0, ROOT + '/tools')
    import make_game_title
    return make_game_title.smdh_names(smdh)


def game_version(game_dir):
    """the game's version text for the Homebrew Menu, such as "1.1.7":
    - the game folder's version.txt (its first line), when the user wrote one: the 3DS keeps no version text of its own;
    - else, with an update in the folder (update_title.bin, am's title info, the title version at byte 16), that number split
      the way the 3DS splits it: major (6 bits), minor (6 bits), micro (4 bits). Nintendo's updates seldom follow it
      (an update's version can read 34.30.0), so version.txt is the way to the version the game shows;
    - else 1.0.0, the base game"""
    try:
        with open(f'{game_dir}/version.txt', encoding='utf-8-sig') as f:
            t = f.readline().strip()
        if t:
            return t[:15]  # (the NACP's display version holds 16 bytes with its end)
    except OSError:
        pass
    try:
        d = open(f'{game_dir}/update_title.bin', 'rb').read()
        if len(d) >= 18:
            v = struct.unpack_from('<H', d, 16)[0]
            return '%d.%d.%d' % (v >> 10, (v >> 4) & 0x3F, v & 0xF)
    except OSError:
        pass
    return '1.0.0'


def own_icon(path, out_jpg):
    """a picture of the user's for the Homebrew Menu (JPEG, PNG, BMP, WebP, any size): a 256x256 JPEG, the picture scaled to fill it and
    cut to the middle. One that is a 256x256 JPEG already goes as it is"""
    try:
        from PIL import Image
    except ImportError:
        return path  # (no PIL: as given; elf2nro takes a 256x256 JPEG)
    im = Image.open(path)
    if im.format == 'JPEG' and im.size == (256, 256) and im.mode == 'RGB':
        return path
    im = im.convert('RGBA')
    back = Image.new('RGBA', im.size, (0, 0, 0, 255))
    im = Image.alpha_composite(back, im).convert('RGB')
    k = 256 / min(im.size)
    im = im.resize((max(256, round(im.width * k)), max(256, round(im.height * k))), Image.LANCZOS)
    x, y = (im.width - 256) // 2, (im.height - 256) // 2
    im.crop((x, y, x + 256, y + 256)).save(out_jpg, 'JPEG', quality=95)
    return out_jpg


def make_nro(name, elf, title, icon, version, author='3ds-nx'):
    out = f'{WORK}/{name}'
    nacp, nro = f'{out}/{name}.nacp', f'{out}/{name}.nro'
    icon = icon or (LIBNX + '/default_icon.jpg' if os.path.exists(LIBNX + '/default_icon.jpg') else None)
    # (made of the ELF, by its date, the names and the icon's picture: the same ones give the NRO there is)
    with open(icon, 'rb') if icon else open(os.devnull, 'rb') as f:
        key = stamp([title, author, version, str(os.path.getmtime(elf)), hashlib.sha1(f.read()).hexdigest(), 'nacp utf-8'])  # (the last: NROs made before the UTF-8 names, made again)
    if os.path.exists(nro) and os.path.exists(nro + '.cmd') and open(nro + '.cmd').read() == key:
        print(f'{nro}: {os.path.getsize(nro) >> 20} MB (the one there was: nothing it is made of changed)')
        return nro
    if os.path.exists(nro + '.cmd'):
        os.remove(nro + '.cmd')
    r = subprocess.run([TOOLS + 'nacptool' + EXE, '--create', title, author, version, nacp], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        sys.exit(r.stdout)
    # The title and author in UTF-8, which the homebrew menu reads: nacptool gets its arguments in Windows' ANSI code page, and
    # "game P game P" came out with a lone 0xe9 byte for the é (its Switch 2 NRO, 2026-12-08). Each of the 16 languages' entries
    # (0x300 bytes: the name in 0x200, the author in 0x100) is written again here.
    with open(nacp, 'r+b') as f:
        data = bytearray(f.read())
        for i in range(16):
            for text, at, room in ((title, i * 0x300, 0x200), (author, i * 0x300 + 0x200, 0x100)):
                b = text.encode('utf-8')[:room - 1]
                while b and (b[-1] & 0xc0) == 0x80:  # (not a character cut in two)
                    b = b[:-1]
                if b and b[-1] >= 0xc0:
                    b = b[:-1]
                data[at:at + room] = b + bytes(room - len(b))
        f.seek(0)
        f.write(data)
    cmd = [TOOLS + 'elf2nro' + EXE, elf, nro, f'--nacp={nacp}']
    if icon:
        cmd.append(f'--icon={icon}')
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        sys.exit(r.stdout)
    open(nro + '.cmd', 'w').write(key)
    print(f'{nro}: {os.path.getsize(nro) >> 20} MB')
    return nro


def link_or_copy(src, dst):
    if os.path.exists(dst):
        if os.path.getsize(dst) == os.path.getsize(src) and os.path.getmtime(dst) >= os.path.getmtime(src):
            return
    try:
        same_drive = os.stat(src).st_dev == os.stat(os.path.dirname(os.path.abspath(dst))).st_dev
    except OSError:
        same_drive = False
    if not same_drive:
        card_copy.room(dst, os.path.getsize(src))  # (before the old one goes: a card without the room keeps the file it had)
    if os.path.exists(dst):
        os.remove(dst)
    try:
        os.link(src, dst)  # romfs.bin can be gigabytes: a hard link when the card's folder is on the same drive
    except OSError:
        try:
            shutil.copy2(src, dst)
        except OSError:
            try:
                os.remove(dst)  # (half a RomFS on the card: the game would start and stop where its files end)
            except OSError:
                pass
            raise


def system_archives_dir(game_dir):
    """where a game's 3DS system files come from: its own system_archives, the tool's games/system_archives (the window's "3DS system
    files"), or one beside the game's folder (a game kept outside the tool's games/; built from another checkout without them, seven games
    went to the card without the font, and one stopped at its start)"""
    shared = ROOT + '/games/system_archives'
    beside = os.path.join(os.path.dirname(os.path.abspath(game_dir)), 'system_archives').replace('\\', '/')
    return next((a for a in (f'{game_dir}/system_archives', shared, beside) if glob.glob(f'{a}/*.romfs')), shared)


SHARED_FONT = '0004009b00014002'


def check_system_archives(game_dir):
    """Before the build: stops when the game's code names a system archive the files lack (it would stop as it starts: the PC builder's
    same check, dumps.archives_named). Returns a warning for the end when the code seems to ask the 3DS for its shared font (APT's
    GetSharedFont request, 0x00440000, as a word) and it isn't there: not certain, so not a stop; the console then names it."""
    if ROOT + '/builder' not in sys.path:
        sys.path.insert(0, ROOT + '/builder')
    import dumps
    archives = system_archives_dir(game_dir)
    have = lambda t: os.path.isfile(f'{archives}/{t}.romfs')
    with open(f'{game_dir}/code.bin', 'rb') as f:
        code = f.read()
    lacking = [t for t in dumps.archives_named(code) if not have(t)]
    if lacking:
        t = lacking[0]
        sys.exit(f'This game reads {dumps.ARCHIVE_NAMES.get(t, "a font")} ({t}) from the 3DS itself, and the 3DS system files don\'t have it: '
                 f'the game would stop as it starts. It is in the {t[:8]} folder of your 3DS: copy it with GodMode9 ([1:] SYSNAND CTRNAND > '
                 f'title) and import it in the window ("3DS system files"), or put <title id>.romfs files in {ROOT}/games/system_archives.')
    word = struct.pack('<I', 0x00440000)
    asks_font = any(code[i:i + 4] == word for i in range(0, len(code) - 3, 4))
    if asks_font and not have(SHARED_FONT):
        return ('WARNING: this game seems to ask the 3DS for its shared font, and the 3DS system files are missing: it may stop as it '
                'starts (the console then says which file). Import them in the window ("3DS system files") and build again.')
    return None


def lay_out_sd(sd, name, nro, game_dir):
    """the card's folders: the NRO for the Homebrew Menu, and the game's own files where the frontend looks for them"""
    os.makedirs(f'{sd}/switch/3ds-nx', exist_ok=True)
    # (the Switch 2's beside the Switch's, under its own name: the game's files are the same for both)
    # Only what changed is written (card_copy.py): the NRO is 20 to 200 MB, and a card takes that at a few MB a second
    card_copy.copy(nro, f'{sd}/switch/3ds-nx/{name}{"-switch2" if TARGET == "switch2" else "-dk" if BACKEND == "deko3d" else ""}.nro')
    if dk_backend() or ONE:
        dk_shaders = shader_tool()
        dk_shaders.card_folder(sd)  # (one another compiler filled moved aside: 3ds-nx/dksh-old-<n>)
        # The shaders every game needs (port/switch/dksh) are not copied to the card: they are in the NRO (write_fixed_shaders), where
        # dkgl.cpp looks before the card. Copied as loose files they were never read, and only grew the card's folder (2026-12-08).
    gd = f'{sd}/3ds-nx/games/{name}'
    os.makedirs(gd + '/exefs', exist_ok=True)
    # your own screen layouts (tools/switch/layouts.py, made in the window): the game's layouts.txt as they are now
    import layouts
    n = layouts.sync_game(game_dir)
    if n is not None:
        print(f'layouts of your own: {n}', flush=True)
    # the game's files, an update's RomFS (update_romfs.bin) and DLC (dlc_contents.bin, dlc_<n>...): flat, as fs.cpp opens them
    for f in glob.glob(game_dir + '/*'):
        b = os.path.basename(f)
        if os.path.isfile(f) and (b.endswith(('.bin', '.romfs')) or b.startswith('dlc_') or b in ('info.json', 'render.txt', 'layouts.txt')):  # (layouts.txt: the game's own screen layouts, layouts_switch.h)
            link_or_copy(f, f'{gd}/{b}')
    for f in glob.glob(f'{game_dir}/exefs/*'):
        if os.path.isfile(f):
            link_or_copy(f, f'{gd}/exefs/{os.path.basename(f)}')
    # system_archives/<title id>.romfs: the 3DS's shared font, Mii data, bad-word list. The game's own, or the ones imported for every game
    # (games/system_archives, as the window's "3DS system files" and the builder keep them): game P game P stops without the font,
    # game K game K without the Mii data
    shared = ROOT + '/games/system_archives'
    archives = system_archives_dir(game_dir)
    for f in glob.glob(f'{archives}/*.romfs'):
        os.makedirs(f'{gd}/system_archives', exist_ok=True)
        link_or_copy(f, f'{gd}/system_archives/{os.path.basename(f)}')
    # the runtime reads the title and regions from exefs/icon.bin (loader.cpp); tools/extract_game.py leaves it beside code.bin
    if os.path.exists(f'{game_dir}/icon.bin') and not os.path.exists(f'{gd}/exefs/icon.bin'):
        link_or_copy(f'{game_dir}/icon.bin', f'{gd}/exefs/icon.bin')
    # and the 3D banner with its jingle, for the screen before the game (launch_switch.cpp): the same
    if os.path.exists(f'{game_dir}/banner.bin') and not os.path.exists(f'{gd}/exefs/banner.bin'):
        link_or_copy(f'{game_dir}/banner.bin', f'{gd}/exefs/banner.bin')
    if not os.path.exists(f'{gd}/exefs/banner.bin'):
        print("  no banner.bin among the game's files: the screen before the game shows its icon, without the jingle "
              '(extract the game again to get it)')
    # what a mod gave for the card rather than the build (builder/mods.py: a texture pack under 3ds-nx/textures/<title id>/)
    extra = 0
    for base, _dirs, files in os.walk(f'{game_dir}/card'):
        for f in files:
            src = os.path.join(base, f)
            dst = os.path.join(sd, os.path.relpath(src, f'{game_dir}/card'))
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            link_or_copy(src, dst)
            extra += 1
    if extra:
        print(f'  mods for the card: {extra} files (texture packs: 3ds-nx/textures/)')
    os.makedirs(f'{sd}/3ds-nx/saves', exist_ok=True)
    print(f'SD card layout in {sd}: copy its switch/ and 3ds-nx/ folders to the card\'s root')
    if not os.path.isdir(f'{gd}/system_archives'):
        print(f'  (no 3DS system files: games that load the shared font or Mii data stop without them. Import yours with the window\'s '
              f'"3DS system files" (3ds-nx.bat), or put <title id>.romfs files in {shared})')


def find_entries_once(game_dir):
    """the code static analysis misses (tables of jumps, return points made by hand: video decoders), written to functions.txt, when the
    game has no such list yet. The window runs the two finders itself; a build from a command line had only a warning, and not even that
    once a run had taught it two addresses: the game stopped at its first video (2026-12-16)"""
    path = f'{game_dir}/functions.txt'
    if os.path.isfile(path):
        with open(path) as f:
            if len(f.read().split()) >= 200:  # (a list the finders made has thousands; what runs taught alone, a few)
                return
    for tool, more in (('find_entries.py', ['--write']), ('cro_entries.py', [])):
        r = subprocess.run([sys.executable, '-u', f'{ROOT}/tools/{tool}', game_dir] + more)
        if r.returncode:
            print(f'warning: {tool} failed: code reached only by hand-written jumps may be missing', flush=True)


def learn_missing(game_dir, sd):
    """the code the console met and had no recompiled code for (core.cpp's dispatch_miss writes <card>/3ds-nx/saves/<title id>/
    missing_functions.txt), added to the game's functions.txt: this build then recompiles to C with it, so each address costs one run.
    Returns how many were new."""
    import json
    try:
        info = json.load(open(f'{game_dir}/info.json'))
        tid = info['program_id'].lower()
        size = struct.unpack_from('<I', open(f'{game_dir}/exheader.bin', 'rb').read(0x40), 0x18)[0]
    except (OSError, KeyError, ValueError, struct.error):
        return 0
    root = os.path.abspath(sd + os.sep if len(sd) == 2 and sd[1] == ':' else sd)
    return learn_missing_file(game_dir, os.path.join(root, '3ds-nx', 'saves', tid, 'missing_functions.txt'))


def learn_missing_file(game_dir, met):
    """learn_missing with the console's list as a file anywhere (the window fetches it over the network too)"""
    import json
    try:
        info = json.load(open(f'{game_dir}/info.json'))
        size = struct.unpack_from('<I', open(f'{game_dir}/exheader.bin', 'rb').read(0x40), 0x18)[0]
    except (OSError, KeyError, ValueError, struct.error):
        return 0
    if not os.path.isfile(met):
        return 0
    path = f'{game_dir}/functions.txt'
    known = set()
    if os.path.isfile(path):
        known = {int(x, 16) for x in open(path).read().split()}
    # the program's text (CRO code goes through cro_entries.py), and the code a mod added in the data segment (info.json's
    # "extra_texts", builder/mods.py): an address there was dropped, and another code mod's 0x005c79f0 would have stopped the
    # game at every build (2026-12-08). Two builds of one title (a game and its modded copy) share the card's list: each takes
    # only what lies in its own code
    # (and the rest of the text's last page: code a patch put there is recompiled too, 3dsrecomp's image.py text_tail)
    size = max(size, info.get('text', {}).get('pages', 0) * 0x1000)
    code = [(0x100000, 0x100000 + size)] + [(e['addr'], e['addr'] + e['size']) for e in info.get('extra_texts', ())]
    got, outside = set(), 0
    for x in open(met).read().split():
        try:
            a = int(x, 16)
        except ValueError:
            continue
        if any(lo <= a & ~1 < hi for lo, hi in code):
            got.add(a)
        elif a:
            outside += 1
    if outside:
        print(f'{outside} addresses in {met} are outside the code of this game (another build of the same title, or a jump gone wrong): not added', flush=True)
    new = got - known
    if new:
        with open(path, 'w', newline='\n') as f:
            f.writelines(f'0x{a:08x}\n' for a in sorted(known | new))
        print(f'{len(new)} addresses the console met without code, from {met}, added to functions.txt: ' +
              ' '.join(f'{a:08x}' for a in sorted(new)[:12]) + (' ...' if len(new) > 12 else ''), flush=True)
    return len(new)


_step_at = time.time()


def step_done(what):
    """one line a step with the seconds it took, so a build's log says where its time went"""
    global _step_at
    now = time.time()
    print(f'[time] {what}: {now - _step_at:.1f} s', flush=True)
    _step_at = now


FIRST_FUNCTION = re.compile(rb'^void [ft]_[0-9a-f]{8}\(CPU \*c, u32 entry\) \{', re.M)


def what_compiles(name, data):
    """the hash of what a generated file compiles to code from: a code file's functions, from the first one on. What stands before
    them is its include and prototypes, which compile to nothing: a file made when each began with guest.h (every function's
    prototype) and the same file with its own prototypes (gen.py's code_head) give the same object, byte for byte (checked on
    every file of a small game and a spread of a large one's, 2026-12-05). Any other file: all of it."""
    m = FIRST_FUNCTION.search(data) if name.startswith('code_') and name.endswith('.c') else None
    return hashlib.sha1(data[m.start():] if m else data).digest()


def c_files(gen_dir):
    """each C file and header of a generated folder: its date and the hash of what it compiles from (what_compiles)"""
    out = {}
    for f in glob.glob(gen_dir + '/*.[chs]'):
        with open(f, 'rb') as fh:
            out[os.path.basename(f)] = (os.stat(f).st_mtime_ns, what_compiles(os.path.basename(f), fh.read()))
    return out


def keep_dates(gen_dir, before):
    """The recompiler writes every file again; one that came out as it was gets its date back, so gcc doesn't compile it again (the
    game's code is most of a build's time: compile_one goes by dates). Not table.c: its date says when the C was last made (need_gen).
    Returns (files the same, files in all)."""
    same = n = 0
    for f in glob.glob(gen_dir + '/*.[chs]'):
        n += 1
        was = before.get(os.path.basename(f))
        if not was or os.path.basename(f) == 'table.c':
            continue
        with open(f, 'rb') as fh:
            if what_compiles(os.path.basename(f), fh.read()) != was[1]:
                continue
        os.utime(f, ns=(was[0], was[0]))
        same += 1
    return same, n


def regenerate(game_dir, name, gen, full=False):
    """The game's C made again when its entries (functions.txt) or the recompiler are newer than it: build3ds.py's own steps (Game,
    need_gen, do_gen), without its check for the PC's toolchain, which recompiling to C doesn't need (only Python). The Switch build
    uses the mixed C (fast code, the video decoder's range the safe way), as build3ds.py --mixed makes it.
    When only the entries changed, and by a few, just those functions are written (patch_entries.py): one new file and the table to
    compile instead of the whole game again. `full` (--full-gen) makes everything again regardless."""
    sys.path.insert(0, ROOT + '/tools/win')
    saved = dict(os.environ)
    import build3ds
    # (build3ds.py sets DEVKITPRO to the Wii U toolchain's copy when it's imported: the link here then looked for switch.ld there)
    os.environ.clear()
    os.environ.update(saved)
    g = build3ds.Game(name, game_dir)
    if gen in (None, 'gen_mixed'):
        g.mixed()
    if gen and g.gen != gen:  # an explicit --gen that this game's analysis wouldn't pick: use it as it is
        return
    # gen.py's RECOMP_PROBE (a debugging aid) is in the C it writes: the C is made again whenever it changes, coming or going, so a
    # build after a probed one never keeps the probes
    probes = os.environ.get('RECOMP_PROBE', '')
    probes_mark = f'{g.gen_dir}/probes.txt'
    if probes != (open(probes_mark).read() if os.path.isfile(probes_mark) else ''):
        full = True
    # the recompiler's AArch64 output (--a64) comes or goes with the option: the C is made again whole when it changed. backend.txt says
    # what the C there was made with; one from before it, whether it has assembly
    a64, a64_mark = os.environ.get('RECOMP_A64') == '1', f'{g.gen_dir}/backend.txt'
    had = open(a64_mark).read().strip() == 'a64' if os.path.isfile(a64_mark) else bool(glob.glob(g.gen_dir + '/code_*.s'))
    if a64 != had:
        full = True
    if build3ds.code_changed(g):  # (the game's code itself changed: all of it made again, not patched with the new entries)
        full = True
    if not full and not build3ds.need_gen(g):
        return
    table = f'{g.gen_dir}/table.c'
    if not full and os.path.isfile(table) and not any(os.path.getmtime(f) > os.path.getmtime(table) for f in build3ds.recompiler_sources()):
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import patch_entries
        if patch_entries.patch(game_dir, log=lambda m: print(m, flush=True)) is not None:
            return
    print(f'recompiling the game to C ({g.gen}): its entries or the recompiler changed', flush=True)
    before = c_files(g.gen_dir) if os.path.isdir(g.gen_dir) else {}
    t = time.time()
    build3ds.do_gen(g, None)
    took = time.time() - t
    if probes:
        open(probes_mark, 'w').write(probes)
    elif os.path.isfile(probes_mark):
        os.remove(probes_mark)
    open(a64_mark, 'w').write('a64\n' if a64 else 'c\n')
    same, n = keep_dates(g.gen_dir, before)
    print(f'[time] the recompiler alone: {took:.1f} s; {same} of {n} files came out as they were (not compiled again)', flush=True)


def ask(prompt):
    """a line from the console, or "" with none to read (Windows calls NUL a terminal: isatty() is true for "< NUL")"""
    try:
        return input(prompt).strip()
    except (EOFError, OSError):
        return ''


def build_universal(jobs):
    """the NRO with no game inside: the runtime and its renderers alone. It lists the 3DS files on
    the card and prepares them there (port/switch/games_menu.cpp); on the card it is switch/toronja-loader/toronja-loader.nro"""
    global UNIVERSAL
    UNIVERSAL = True
    name = 'universal'
    os.makedirs(f'{WORK}/{name}', exist_ok=True)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_lock
    with build_lock.held(f'{WORK}/runtime.lock', 'waiting for another build to finish the runtime it shares with this one'):
        objs = build_runtime(name, jobs)
        if ONE:
            objs = one_nro_objects(objs, jobs)
        objs += [ds_part(jobs), gba_part(jobs)]
    step_done('runtime compiled')
    make_nro(name, link(name, objs), 'Toronja Loader', ROOT + '/tools/direct/icon.jpg', '0.4.6')
    step_done('linked, the NRO made')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', nargs='?', help='the game folder: games/<name>')
    ap.add_argument('--universal', action='store_true', help='(a test) the NRO with no game inside, instead of a game\'s: docs/universal-nro.md')
    ap.add_argument('--gen', help='which generated C to use (default: gen_mixed, gen_abi or gen_safe, the first there)')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--opt', default='-O2', help='optimisation for the game code (default -O2; the A57 has 48 KB of instruction cache a core)')
    ap.add_argument('--sd', help='also lay the files out for the SD card in this folder')
    ap.add_argument('--title', help="the Homebrew Menu's name (default: the game's own, from its icon)")
    ap.add_argument('--icon', help="a picture for the Homebrew Menu, JPEG, PNG, BMP or WebP of any size, made 256x256 (default: the game's own icon)")
    ap.add_argument('--version', help="(not for releases) the Homebrew Menu's version text instead of the game's: its version.txt, "
                                      "else its update's title version as major.minor.micro, else 1.0.0; and the renderer")
    ap.add_argument('--work', help='where objects go (default build_switch/; THREEDS_NX_WORK too)')
    ap.add_argument('--target', default='switch', choices=('switch', 'switch2'),
                    help='switch (the default), or switch2: an NRO for the Switch 2, built with ounce-devkit (objects in <work>/switch2)')
    ap.add_argument('--backend', default='gl', choices=('gl', 'deko3d', 'drako3d', 'both', 'zink'),
                    help='gl (the default: OpenGL, Mesa), or deko3d: the same backend over deko3d, shaders compiled on the PC '
                         '(objects in <work>/dk, the NRO <name>-dk.nro), or both: one NRO with both, and the screen before the game '
                         'chooses between them. Switch 2 (one NRO, <name>-switch2.nro): gl and zink are OpenGL through Zink (with the '
                         'software rasterizer), drako3d (or deko3d) the deko3d renderer over drako3d, shaders compiled on the PC by '
                         'uam2, and both all of them')
    ap.add_argument('--start-view', default='banner', choices=('banner', 'icon'),
                    help="what the screen before the game shows until the player chooses in the game's menu: the game's 3D banner "
                         "(the default; its icon when the game has none), or its icon. The banner's jingle plays with either")
    ap.add_argument('--fast-loads', type=int, default=0, choices=(0, 1, 2, 3),
                    help="how long the game's loads take until the player chooses on the console: 0 as on a 3DS (the default), "
                         "1 twice as fast, 2 four times, 3 the fastest (a game that loads while it plays may misbehave with the faster)")
    ap.add_argument('--fps60', type=int, nargs='?', const=1, default=0, choices=(0, 1, 2, 3, 4, 5),
                    help="frames made in between the game's own, from its start until the player chooses in its menus; they can show "
                         "graphical glitches. 1: while it runs at a steady 30, a frame halfway between each two of its own is shown, its "
                         "models moved halfway (one frame later). 2: also fills the frames a game of 60 misses when it slows down. 3: up "
                         "to 120 a second (--target switch2, where the screen runs at 120 Hz). 4: fills the frames a game of 30 misses, "
                         "up to 30. 5: 30 a second always, up to three made frames for each of the game's")
    ap.add_argument('--fsr', type=int, nargs='?', const=1, default=0, choices=(0, 1, 2, 3),
                    help="the game starts with FSR 1 on (until the player chooses in its menus): the GPU enlarges the picture to the "
                         "screen's with AMD's filter, sharper than the plain one. 2: sharper still. 3: a lighter form, for a good part less of the GPU's time")
    ap.add_argument('--a64', action='store_true', default=os.environ.get('RECOMP_A64') == '1',
                    help="faster first build: most of the game's code is written as AArch64 assembly by the recompiler, not as C for gcc "
                         "(RECOMP_A64=1 does the same); changing it makes the game's code again")
    ap.add_argument('--no-gen', action='store_true', help="don't recompile the game to C even if its entries changed")
    ap.add_argument('--full-gen', action='store_true',
                    help="recompile the whole game to C again even when only a few entries are new (those alone are added otherwise)")
    ap.add_argument('--no-shaders', action='store_true',
                    help="deko3d: don't compile the game's shaders on this PC (dk_shaders.py prepare): the console then compiles each the "
                         "first time it appears, a stutter each")
    args = ap.parse_args()
    global JOBS, START_VIEW, FAST_LOADS, FPS60, FSR
    JOBS = args.jobs
    START_VIEW = args.start_view
    FAST_LOADS = args.fast_loads
    if args.fps60 == 3 and args.target != 'switch2':
        sys.exit('--fps60 3 (120 a second) is for --target switch2')
    FPS60 = args.fps60
    FSR = args.fsr
    os.environ['RECOMP_A64'] = '1' if args.a64 else '0'  # (gen.py reads it)
    if args.work:
        global WORK
        WORK = os.path.abspath(args.work).replace('\\', '/')
    set_target(args.target)
    global ONE
    if args.target == 'switch2' and args.backend in ('both', 'drako3d', 'deko3d'):
        # drako3d's shaders are compiled by uam2 (dk_shaders.uam2_command): without it on this PC the NRO is OpenGL's (Zink) alone
        found = shader_tool().uam2_available()
        if not found:
            print('Switch 2: no uam2 on this PC (the drako3d renderer\'s shader compiler, github.com/ouncebrew/uam2; on Windows in WSL, '
                  'third_party/drako3d/README-3ds-nx.md): this NRO has OpenGL through Zink and the software rasterizer only', flush=True)
            args.backend = 'gl'
        else:
            print(f'Switch 2: the drako3d renderer too, its shaders by {found}', flush=True)
    if args.backend == 'both' and (args.target == 'switch2' or not os.environ.get('THREEDS_NX_TWO_NROS')):
        # one NRO with both renderers (one_nro_objects): the OpenGL build, deko3d's renderer added (the Switch 2's: drako3d's, beside
        # OpenGL through Zink and the software rasterizer)
        ONE = True
        args.backend = 'gl'
    if args.backend == 'both':  # (THREEDS_NX_TWO_NROS=1: each renderer's NRO, as before; the game's code compiled once for both)
        rest = [a for a in sys.argv[1:] if a != 'both']
        i = rest.index('--backend')
        del rest[i]
        for b in ('gl', 'deko3d'):
            print(f'==== {b}', flush=True)
            r = subprocess.run([sys.executable, '-u', os.path.abspath(__file__)] + rest + ['--backend', b], env=dict(os.environ, THREEDS_NX_BOTH='1'))
            if r.returncode:
                sys.exit(r.returncode)
        name = os.path.basename(os.path.abspath(args.game).rstrip('/').rstrip(chr(92)))
        ready = f'{os.path.abspath(args.work) if args.work else WORK}/{name}/sd'.replace(chr(92), '/')
        if not args.sd and sys.stdin.isatty():
            got = ask("Type the SD card's drive or folder to copy everything there now (Enter: leave it on this PC): ")
            if got:
                sd = os.path.abspath(got + os.sep if len(got) == 2 and got[1] == ':' else got)
                shutil.copytree(ready, sd, dirs_exist_ok=True)
                print(f'copied {ready} onto {sd}')
        return
    global GAME_WORK, GAME_DEFS
    GAME_WORK, GAME_DEFS = WORK, list(DEFS)
    set_backend(args.backend)

    if not os.path.exists(A64 + 'gcc' + EXE):
        sys.exit(f'no devkitA64 at {DKP}: install devkitPro with the switch-dev group (https://devkitpro.org/wiki/Getting_Started), or set DEVKITPRO')
    if args.universal:
        return build_universal(args.jobs)
    if not args.game:
        ap.error('which game? games/<name>')
    game_dir = os.path.abspath(args.game).replace('\\', '/')
    name = os.path.basename(game_dir.rstrip('/'))
    for f in ('exheader.bin', 'code.bin'):
        if not os.path.exists(f'{game_dir}/{f}'):
            sys.exit(f'no {f} in {game_dir}: extract the game first (tools/extract_game.py)')
    build_kind(game_dir, name)
    archives_warning = check_system_archives(game_dir)
    if archives_warning:
        print(archives_warning, flush=True)
    if not args.no_gen:
        # One game to C at a time among builds running at once (the window's queue): the recompiler already takes every core and
        # gigabytes, and three side by side filled 16 GB and ran ~100 times slower (2026-12-07). gcc's part still runs side by side.
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        import build_lock
        with build_lock.held(os.path.join(tempfile.gettempdir(), '3ds-nx-tools', 'recompiler.lock'),
                             'waiting for another build to finish turning its game into C (one at a time: each takes every core)'):
            if args.sd:
                learn_missing(game_dir, args.sd)
            find_entries_once(game_dir)
            regenerate(game_dir, name, args.gen, args.full_gen)
    step_done('the game to C (entries learnt, recompiled or patched)')
    gen = args.gen or next((g for g in ('gen_mixed', 'gen_abi', 'gen_safe') if os.path.isdir(f'{game_dir}/{g}')), 'gen_abi')
    gen_dir = f'{game_dir}/{gen}'
    if not os.path.isdir(gen_dir):
        sys.exit(f'no {gen_dir}: the game has no recompiled C (python tools/win/build3ds.py gen {name})')

    if not os.path.isfile(f'{game_dir}/functions.txt'):
        print(f'warning: no functions.txt in {game_dir}: code reached only by hand-written jumps (video decoders) will be missing, and the '
              f'game stops there. Run  tools/find_entries.py {game_dir} --write  and  tools/cro_entries.py {game_dir}  (this build recompiles to C again by itself).', flush=True)
    os.makedirs(f'{WORK}/{name}', exist_ok=True)
    # (the runtime's objects are every game's: another build at the same time waits for these, build_lock.py)
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import build_lock
    with build_lock.held(f'{WORK}/runtime.lock', 'waiting for another build to finish the runtime it shares with this one'):
        objs = build_runtime(name, args.jobs)
        if ONE:
            objs = one_nro_objects(objs, args.jobs)
    step_done('runtime compiled')
    objs += build_game(name, gen_dir, args.jobs, args.opt)
    step_done("the game's C compiled")
    elf = link(name, objs)
    long_name, publisher = game_names(game_dir)
    icon = own_icon(args.icon, f'{WORK}/{name}/own_icon.jpg') if args.icon else game_icon(game_dir, f'{WORK}/{name}/icon.jpg')
    # The version: the game's, and on the Switch which renderer this NRO is (each its own NRO there), so the Homebrew Menu tells them
    # apart. The author: the game's publisher as its icon names it, never changed (the title and icon can be).
    version = args.version or game_version(game_dir) + ('' if ONE or TARGET == 'switch2' else ' (deko3d)' if BACKEND == 'deko3d' else ' (OpenGL)')
    nro = make_nro(name, elf, args.title or long_name or smdh_title(game_dir) or name, icon, version, publisher or '3ds-nx')
    step_done('linked, the NRO made')
    def card(got):  # ("I:" alone would be that drive's current folder: a bare drive is its root)
        return os.path.abspath(got + os.sep if len(got) == 2 and got[1] == ':' else got).replace('\\', '/')
    sd = card(args.sd) if args.sd else None
    shaders = None
    if (dk_backend() or ONE) and not args.no_shaders:
        # every shader the game's files show, compiled here once: the console then finds them in its pack instead of compiling each
        # as it first appears (a stutter each). Kept in the work folder between builds: a later build compiles only what changed.
        sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
        dk_shaders = shader_tool()
        print("shaders: making and compiling what the game's files show (the first time for a game takes several minutes)", flush=True)
        shaders = f'{WORK}/{name}/dksh'
        dk_shaders.prepare(game_dir, shaders, jobs=max(args.jobs, 4), card=sd)  # (a card's runs add what they met: fs_keys.bin)
        step_done('shaders made and compiled')
    # Everything for the card, laid out as it is, on this PC: pasted onto the card's root it's ready. The game's files are hard links
    # (no second copy of a romfs); the shaders are the game's own pack (3ds-nx/cache/<title id>/shaders.bin), so pasting it over a card
    # replaces nothing the console compiled itself, or another game's. One folder for both renderers' NROs (--backend both).
    # (the Switch 2's in the Switch's folder: its NRO is <name>-switch2.nro, the game's files the same, so one paste serves both consoles)
    ready = f'{(GAME_WORK or WORK)[:-len("/switch2")] if TARGET == "switch2" else GAME_WORK or WORK}/{name}/sd'
    lay_out_sd(ready, name, nro, game_dir)
    if shaders:
        dk_shaders.install(shaders, ready, game_dir)
    print(f'ready for the card: paste the switch and 3ds-nx folders in {ready} onto its root', flush=True)
    if not sd and sys.stdin.isatty() and not os.environ.get('THREEDS_NX_BOTH'):  # (both: asked once, after the second)
        got = ask("Or type the SD card's drive or folder to copy them there now (Enter: leave them on this PC): ")
        if got:
            sd = card(got)
    if sd:
        lay_out_sd(sd, name, nro, game_dir)
        if shaders:
            dk_shaders.install(shaders, sd, game_dir)
    step_done('laid out for the card' + (' and copied onto it' if sd else ''))
    if shaders:
        print(dk_shaders.STUTTER_NOTE)
    if archives_warning:
        print(archives_warning, flush=True)


if __name__ == '__main__':
    main()
