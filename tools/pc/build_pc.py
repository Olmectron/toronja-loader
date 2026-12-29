"""Toronja Loader for a PC: the console's own runtime, frontend and list of games (port/switch, port/direct), compiled over port/desktop,
which stands for the console, with the translator writing x86-64 code instead of AArch64's. Windows for now, with MinGW-w64:

    python tools/pc/build_pc.py [--out <folder>] [--work <folder>] [--jobs <n>]

C:/msys64/mingw64/bin is where the compiler is looked for first, then the PATH. The program is one file, with no libraries beside it."""
import argparse, concurrent.futures, glob, hashlib, os, subprocess, sys

ROOT = os.path.abspath(os.path.dirname(__file__) + '/../..').replace('\\', '/')
RT, PORT = ROOT + '/third_party/3dsrecomp/runtime', ROOT + '/port'
VERSION = '0.4.6'
SKIP = {'frontend.cpp', 'main.cpp', 'host_sdl.cpp', 'watch.cpp'}
FRONTEND = ['frontend_switch', 'picture', 'games_menu', 'launch_switch', 'prepare_game', 'gl_backend', 'banner_gl', 'audio_switch']  # of port/switch


def interface_hash():
    sys.path.insert(0, ROOT + '/tools/switch')
    import make_module
    return make_module.interface_hash()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', default=ROOT + '/out/pc')
    ap.add_argument('--work', default=ROOT + '/build/pc')
    ap.add_argument('--jobs', type=int, default=max(1, (os.cpu_count() or 4) // 2))
    ap.add_argument('--console', action='store_true', help='(for tests) with a text window: what it prints can be read')
    a = ap.parse_args()
    if os.path.isdir('C:/msys64/mingw64/bin'):  # (first: another g++ in the PATH may not be MinGW's)
        os.environ['PATH'] = 'C:\\msys64\\mingw64\\bin;' + os.environ['PATH']
    os.makedirs(a.work, exist_ok=True)
    os.makedirs(a.out, exist_ok=True)
    base = ['g++', '-std=gnu++20', '-O2', '-g0', '-w', f'-ffile-prefix-map={ROOT}/=', '-march=x86-64-v2', '-fno-strict-aliasing', '-ffunction-sections', '-D_FILE_OFFSET_BITS=64', '-DTORONJA_DESKTOP',
            '-DTRANSLATOR_X64', '-DRECOMP_UNIVERSAL', '-DRECOMP_MODULES', '-DRECOMP_GAME_NAME="universal"', f'-DRECOMP_INTERFACE_HASH=0x{interface_hash():08x}u',
            '-include', PORT + '/desktop/desktop.h']
    runtime = [f'-I{RT}', f'-I{RT}/audio', f'-I{RT}/gpu', f'-I{RT}/services']
    # the runtime as on any PC; its GPU half and the frontend as on the console, over port/desktop's libnx
    pc = base + [f'-I{PORT}/pc/win', f'-I{PORT}/pc', f'-I{PORT}/desktop/nx'] + runtime
    nx = base + ['-D__SWITCH__', '-DRENDERER_ID="gl"', f'-I{PORT}/desktop/nx', f'-I{PORT}/desktop', f'-I{PORT}/switch', f'-I{PORT}/pc/win', f'-I{PORT}/wiiu', f'-I{PORT}'] + runtime
    items = [(s, pc) for p in ('/*.cpp', '/services/*.cpp', '/audio/*.cpp') for s in glob.glob(RT + p) if os.path.basename(s) not in SKIP]
    items += [(s, nx) for s in glob.glob(RT + '/gpu/*.cpp')]
    items += [(f'{PORT}/switch/{n}.cpp', nx) for n in FRONTEND]
    items += [(s, nx) for p in ('/translator/*.cpp', '/direct/*.cpp', '/desktop/*.cpp') for s in glob.glob(PORT + p)]
    # the DS's side: its processors, sound and pictures as they are, and its frontend as on the console with OpenGL in deko3d's place
    text = ''.join(f'static const char ds_{os.path.basename(p)[:-5]}[] = R"GLSL({open(p, encoding="utf-8").read()})GLSL";\n' for p in sorted(glob.glob(PORT + '/ds/switch/shaders/*.glsl')))
    if not os.path.exists(a.work + '/ds_shaders.h') or open(a.work + '/ds_shaders.h', encoding='utf-8').read() != text:
        open(a.work + '/ds_shaders.h', 'w', encoding='utf-8', newline='\n').write(text)
    sys.path.insert(0, ROOT + '/tools/switch')
    import build_ds, filter_texts
    filter_texts.write(a.work)
    nx += [f'-I{a.work}']
    ds = ['-DDS_JIT', '-DDS_LIBRARY', '-DDS_UNIVERSAL', f'-I{a.work}']
    items += [(s, base + ds + twice) for s in glob.glob(PORT + '/ds/*.cpp') for twice in ([], build_ds.SECOND)]
    items += [(s, nx + ds) for s in [f'{PORT}/ds/switch/{n}.cpp' for n in ('main', 'audio', 'overlay')] + [PORT + '/ds/desktop/present_gl.cpp']]
    items += [(f'{PORT}/wiiu/{n}.cpp', nx) for n in ('shadergen', 'shaderkeys')] + [(PORT + '/pc/win/win_compat.cpp', pc)]

    def compile_one(item):
        src, flags = item[0].replace('\\', '/'), item[1]
        tag = hashlib.sha1(' '.join(flags).encode()).hexdigest()[:8]
        obj = f'{a.work}/{os.path.relpath(src, ROOT).replace(os.sep, "_").replace("/", "_")}.{tag}.o'
        dep = obj[:-2] + '.d'
        if os.path.exists(obj) and os.path.exists(dep):
            made = os.path.getmtime(obj)
            needs = open(dep, encoding='utf-8', errors='replace').read().replace('\\\n', ' ').split(': ', 1)[1].split()
            if all(os.path.exists(n) and os.path.getmtime(n) <= made for n in needs):
                return obj, ''
        r = subprocess.run(flags + ['-MMD', '-MF', dep, '-c', src, '-o', obj], capture_output=True, text=True, errors='replace')
        if r.returncode:
            if os.path.exists(obj):
                os.remove(obj)
            return None, f'== {os.path.relpath(src, ROOT)}\n' + r.stderr
        return obj, r.stderr

    items.sort(key=lambda i: -os.path.getsize(i[0]))
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        done = list(ex.map(compile_one, items))
    failed = [t for o, t in done if not o]
    if failed:
        print('\n'.join(failed))
        return f'{len(failed)} of {len(items)} files did not compile'
    # the icon, the version, and UTF-8 as the way names are written in every call
    res = a.work + '/program.res.o'
    subprocess.run(['windres', '-I', PORT + '/desktop', f'-DVERSION=\\"{VERSION}\\"', f'-DVERSION_NUMBERS={VERSION.replace(".", ",")},0', PORT + '/desktop/program.rc', '-O', 'coff', '-o', res], check=True)
    exe = a.out + '/toronja-loader.exe'
    link = ['g++', '-static', '-s', '-Wl,--gc-sections', '-Wl,--wrap=rename,--wrap=remove'] + ([] if a.console else ['-mwindows']) + ['-o', exe]
    libs = ['-lz', '-lopengl32', '-lgdi32', '-luser32', '-lwinmm', '-lxinput9_1_0', '-lole32', '-luuid', '-ldwmapi', '-lshell32', '-lws2_32', '-lbcrypt']
    rsp = a.work + '/objects.txt'
    open(rsp, 'w').write('\n'.join([o for o, _ in done] + [res]))
    subprocess.run(link + ['@' + rsp] + libs, check=True)
    print(f'{exe}: {os.path.getsize(exe) / 1e6:.1f} MB')


if __name__ == '__main__':
    sys.exit(main())
