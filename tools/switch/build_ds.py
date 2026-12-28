"""A DS or DSi game of the user's own card as Switch homebrew: the DS runtime (port/ds) compiled for the console, an NRO with the
game's title and icon from its card's banner, and the card image laid out where the NRO looks for it.

    python tools/switch/build_ds.py <game.nds> [--name NAME] [--sd I:] [--work DIR]

The card's folder: switch/3ds-nx/<name>.nro and 3ds-nx/games/<name>/rom.nds (the save goes to 3ds-nx/saves/ds/<name>.sav).
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = os.path.join(ROOT, 'port', 'ds').replace('\\', '/')
sys.path.insert(0, HERE)


def devkitpro():
    d = os.environ.get('DEVKITPRO') or ('C:/devkitPro' if os.name == 'nt' else '/opt/devkitpro')
    if os.name == 'nt' and not os.path.isdir(d + '/devkitA64') and os.path.isdir('C:/devkitPro'):
        d = 'C:/devkitPro'
    return d.replace('\\', '/')


DKP = devkitpro()
EXE = '.exe' if os.name == 'nt' else ''
A64 = f'{DKP}/devkitA64/bin/aarch64-none-elf-'
LIBNX = f'{DKP}/libnx'
TOOLS = f'{DKP}/tools/bin/'
ARCH = ['-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft', '-fPIE']
TARGET = 'switch'
INC = ['-isystem', f'{LIBNX}/include']
# port/ds's own sources again, as a second DS at the console (port/ds/core.h)
SECOND = ['-Dds=ds2', '-DDS_SEAT=1', '-Djit_interp_arm=jit_interp_arm2', '-Djit_interp_thumb=jit_interp_thumb2']
GPU_OBJS = []  # (third_party's deko3d, or drako3d on the Switch 2: set_target)
LINK_LIBS = [f'-L{LIBNX}/lib']


def set_target(target, work, jobs):
    """the GPU's library compiled here: third_party/deko3d (devkitPro's has defects its README lists). The Switch 2: libounce and its
    compiler flags from build_switch.py, drako3d (third_party/drako3d: deko3d's API for its GPU), and the presenter's shaders by uam2"""
    global TARGET, ARCH, LIBNX, INC, GPU_OBJS, LINK_LIBS
    import build_switch as b
    if target != 'switch2':
        items = b.deko3d_items(f'{work}/deko3d')
        b.compile_all(items, jobs, 'deko3d')
        GPU_OBJS = [o for _, o, _ in items]
        return
    b.set_target('switch2')
    TARGET, ARCH, LIBNX = 'switch2', b.ARCH, b.LIBNX
    INC = ['-D__SWITCH2__', '-DDS_DRAKO', f'-I{ROOT}/third_party/drako3d/compat', f'-I{ROOT}/third_party/drako3d/include', '-isystem',
           f'{DKP}/portlibs/switch2/include', '-isystem', f'{LIBNX}/include']
    items = b.drako3d_items(f'{work}/drako3d')
    b.compile_all(items, jobs, 'drako3d')
    # (-lkaihen: it names kaihen-jit.o, kaiHEN's provider of libnx's Jit, for the translator that runs on the console, port/ds/jit.cpp)
    GPU_OBJS = [o for _, o, _ in items]
    LINK_LIBS = [f'-L{DKP}/portlibs/switch2/lib', f'-L{LIBNX}/lib', '-lkaihen']


def header(rom):
    """the card's header: its title, code, and where the banner is"""
    with open(rom, 'rb') as f:
        h = f.read(0x200)
        if len(h) < 0x200:
            sys.exit(f'{rom}: too small for a DS card image')
        banner_off = struct.unpack_from('<I', h, 0x68)[0]
        banner = b''
        if banner_off:
            f.seek(banner_off)
            banner = f.read(0x23c0)
    unit = h[0x12]
    return {'title': h[0:12].rstrip(b'\0').decode('ascii', 'replace'), 'code': h[12:16].decode('ascii', 'replace'),
            'dsi': bool(unit & 2), 'banner': banner}


def banner_title(banner, lang=1):
    """the banner's title in a language (1 English), its lines: the name first, the maker last"""
    if len(banner) < 0x840:
        return []
    raw = banner[0x240 + lang * 0x100:0x240 + (lang + 1) * 0x100]
    text = raw.decode('utf-16-le', 'replace').split('\0')[0]
    return [l.strip() for l in text.split('\n') if l.strip()]


def banner_icon(banner, out_jpg):
    """the banner's 32x32 icon (4 bits a pixel, 16 colours), as the 256x256 JPEG the Homebrew Menu shows"""
    if len(banner) < 0x240:
        return None
    try:
        from PIL import Image
    except ImportError:
        return None
    bits, pal = banner[0x20:0x220], banner[0x220:0x240]
    colours = []
    for i in range(16):
        c = struct.unpack_from('<H', pal, i * 2)[0]
        r, g, b = c & 31, (c >> 5) & 31, (c >> 10) & 31
        colours.append((r << 3 | r >> 2, g << 3 | g >> 2, b << 3 | b >> 2))
    im = Image.new('RGB', (32, 32), (255, 255, 255))
    for tile in range(16):
        tx, ty = tile % 4, tile // 4
        for y in range(8):
            for x in range(8):
                byte = bits[tile * 32 + y * 4 + x // 2]
                idx = (byte >> 4) if x & 1 else (byte & 15)
                if idx:
                    im.putpixel((tx * 8 + x, ty * 8 + y), colours[idx])
    im.resize((256, 256), Image.NEAREST).save(out_jpg, quality=95)
    return out_jpg


def short_name(info, rom):
    """a folder name: the file's name, plain letters and digits"""
    base = os.path.splitext(os.path.basename(rom))[0].lower()
    base = re.sub(r'\(.*?\)|\[.*?\]', '', base)
    base = re.sub(r'[^a-z0-9]+', '-', base).strip('-')
    return base[:32] or info['code'].lower()


def shaders(work):
    """the presenter's shaders (port/ds/switch/shaders/*.glsl: _vsh vertex, _fsh fragment), compiled by deko3d's uam into a C file of
    their .dksh bytes, ds_<name> and ds_<name>_size; compiled again only when one changed"""
    sdir = f'{SRC}/switch/shaders'
    paths = [f'{sdir}/{f}' for f in sorted(os.listdir(sdir)) if f.endswith('.glsl')]
    # the picture filters (port/filters), between what filter_text.h has for before and after them, as present_dk.cpp joins them
    import filter_texts
    parts = dict(re.findall(r'char (\w+)\[\] = R"GLSL\((.*?)\)GLSL"', open(f'{SRC}/switch/filter_text.h', encoding='utf-8').read(), re.S))
    os.makedirs(f'{work}/dksh', exist_ok=True)
    hashes = {}
    for f in filter_texts.files():
        text = open(f, encoding='utf-8').read()
        text = parts['ds_filter_head'] + text + parts['ds_filter_tail_3d' if re.search(r'(?m)^// 3d: as it is\s*$', text) else 'ds_filter_tail']
        name = 'filter_%d_fsh' % len(hashes)
        h = 0xcbf29ce484222325
        for b in text.encode():
            h = (h ^ b) * 0x100000001b3 & (1 << 64) - 1
        hashes[name] = h
        paths.append(f'{work}/dksh/{name}.glsl')
        open(paths[-1], 'w', encoding='utf-8', newline='\n').write(text)
    key = hashlib.sha1(b''.join(open(f, 'rb').read() + os.path.basename(f).encode() for f in paths) + TARGET.encode()).hexdigest()
    out = f'{work}/ds_shaders.c'
    if os.path.exists(out) and os.path.exists(out + '.key') and open(out + '.key').read() == key:
        return out
    lines = ['// the presenter shaders, compiled by uam (tools/switch/build_ds.py)', 'typedef unsigned char u8;', 'typedef unsigned int u32;']
    for f in paths:
        base = os.path.basename(f)[:-5]
        dksh = f'{work}/dksh/{base}.dksh'
        stage = 'vert' if base.endswith('_vsh') else 'frag'
        if TARGET == 'switch2':  # (uam2, in WSL on Windows: tools/switch/dk_shaders.py)
            import dk_shaders
            dk_shaders.TARGET = 'switch2'
            cmd = dk_shaders.uam2_command() + ['-s', stage, '-o', dk_shaders.host_path(dksh), dk_shaders.host_path(f)]
        else:
            cmd = [TOOLS + 'uam' + EXE, '-s', stage, '-o', dksh, f]
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        if r.returncode:
            sys.exit(f'{f}: uam failed:\n{r.stdout}')
        data = open(dksh, 'rb').read()
        lines.append('__attribute__((aligned(256))) const u8 ds_%s[] = {%s};' % (base, ','.join(str(b) for b in data)))
        lines.append('const u32 ds_%s_size = %d;' % (base, len(data)))
    lines.append('const struct { unsigned long long hash; const u8 *data; u32 size; } ds_filters[] = {%s {0, 0, 0}};' % ''.join(
        '{0x%016xull, ds_%s, sizeof ds_%s}, ' % (h, n, n) for n, h in hashes.items()))
    open(out, 'w', newline='\n').write('\n'.join(lines) + '\n')
    open(out + '.key', 'w').write(key)
    return out


def compile_all(work, name, jobs, extra=(), gen=None):
    """the runtime's C++ (and, with gen, the game's ARM9 as C from recomp_ds.py: its files, and the runtime built for it), the
    frontend, its deko3d presenter and its shaders"""
    srcs = [f'{SRC}/{f}' for f in sorted(os.listdir(SRC)) if f.endswith('.cpp')] + [f'{SRC}/switch/main.cpp', f'{SRC}/switch/present_dk.cpp', f'{SRC}/switch/audio.cpp', f'{SRC}/switch/overlay.cpp', f'{SRC}/../switch/picture.cpp',
                                                                                      shaders(work)]
    import filter_texts
    filter_texts.write(work)
    extra = list(extra) + ['-I', work]
    second = extra + ['-DDS_JIT'] + SECOND  # (never recompiled: it has the translator)
    if gen:
        srcs += [f'{gen}/{f}' for f in sorted(os.listdir(gen)) if f.endswith('.c')]
        extra = list(extra) + ['-DDS_RECOMP', '-I', gen] + (['-DDS_RECOMP7'] if os.path.exists(f'{gen}/cpu7.h') else [])
    heads = [f'{d}/{h}' for d in (SRC, f'{SRC}/switch', f'{SRC}/../translator') for h in sorted(os.listdir(d)) if h.endswith('.h')] + ([f'{gen}/cpu.h'] if gen else []) + ([f'{gen}/cpu7.h'] if gen and os.path.exists(f'{gen}/cpu7.h') else [])
    heads_hex = ''.join(open(h, 'rb').read().hex() for h in heads)
    objs = []
    procs = []
    os.makedirs(f'{work}/obj', exist_ok=True)
    for s, more, tail in [(s, extra, '') for s in srcs] + [(s, second, '_2') for s in srcs if os.path.dirname(s) == SRC]:
        is_c = s.endswith('.c')
        obj = f'{work}/obj/' + os.path.basename(s).rsplit('.', 1)[0] + tail + ('.c.o' if is_c else '.o')
        defs = [f'-DDS_GAME_NAME="{name}"'] if s.endswith('switch/main.cpp') else []
        lang = ['-std=gnu11'] if is_c else ['-std=gnu++17']
        cmd = [A64 + ('gcc' if is_c else 'g++') + EXE] + ARCH + ['-D__SWITCH__'] + INC + lang + [
            '-O2', '-g0', '-w', '-ffunction-sections', '-fno-strict-aliasing'] + more + defs + ['-c', s, '-o', obj]
        key = hashlib.sha1(('\0'.join(cmd) + open(s, 'rb').read().hex() + heads_hex).encode()).hexdigest()
        objs.append(obj)
        if os.path.exists(obj) and os.path.exists(obj + '.key') and open(obj + '.key').read() == key:
            continue
        procs.append((subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True), obj, key, s))
        while len([p for p in procs if p[0].poll() is None]) >= jobs:
            procs[0][0].wait()
    bad = False
    for p, obj, key, s in procs:
        out, _ = p.communicate()
        if p.returncode:
            print(f'{s}:\n{out}')
            bad = True
        else:
            open(obj + '.key', 'w').write(key)
    if bad:
        sys.exit('the runtime didn\'t compile')
    return objs


def recompile(rom, gen, calls=None, arm7=False, calls7=None):
    """the game's ARM9 program as C (tools/ds/recomp_ds.py), into gen; again only when the card or the recompiler changed"""
    rdir = os.path.join(ROOT, 'third_party', '3dsrecomp', 'tools', 'recomp')
    tool = os.path.join(ROOT, 'tools', 'ds', 'recomp_ds.py')
    h = hashlib.sha1()
    for f in [rom, tool] + [os.path.join(rdir, x) for x in sorted(os.listdir(rdir)) if x.endswith('.py')] + ([calls] if calls else []) + ([calls7] if calls7 else []):
        h.update(open(f, 'rb').read())
    h.update(b'arm7' if arm7 else b'')
    stamp = f'{gen}/.key'
    if os.path.exists(stamp) and open(stamp).read() == h.hexdigest():
        return gen
    if os.path.isdir(gen):
        for f in os.listdir(gen):
            os.remove(os.path.join(gen, f))
    os.makedirs(gen, exist_ok=True)
    r = subprocess.run([sys.executable, tool, rom, gen] + ([calls] if calls else []) + (['--arm7'] if arm7 else [])
                       + ([f'--calls7={calls7}'] if arm7 and calls7 else []), stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    if r.returncode:
        sys.exit('the recompiler failed:\n' + r.stdout[-4000:])
    print(next((l for l in r.stdout.splitlines() if l.startswith('functions')), 'recompiled'))
    open(stamp, 'w').write(h.hexdigest())
    return gen


def link(work, name, objs):
    elf = f'{work}/{name}.elf'
    cmd = [A64 + 'g++' + EXE, f'-specs={LIBNX}/switch.specs', '-g0'] + ARCH + ['-Wl,--gc-sections'] + objs + GPU_OBJS + LINK_LIBS + ['-lnx', '-lm',
                                                                                                          '-lpthread',
                                                                                                          '-o', elf]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if r.returncode:
        sys.exit('the link failed:\n' + r.stdout[-4000:])
    return elf


def make_nro(work, name, elf, title, author, icon):
    nacp, nro = f'{work}/{name}.nacp', f'{work}/{name}.nro'
    r = subprocess.run([TOOLS + 'nacptool' + EXE, '--create', title, author, '1.0', nacp], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    if r.returncode:
        sys.exit(r.stdout)
    with open(nacp, 'r+b') as f:  # (the names in UTF-8, as build_switch.py writes them)
        data = bytearray(f.read())
        for i in range(16):
            for text, at, room in ((title, i * 0x300, 0x200), (author, i * 0x300 + 0x200, 0x100)):
                b = text.encode('utf-8')[:room - 1]
                data[at:at + room] = b + bytes(room - len(b))
        f.seek(0)
        f.write(data)
    cmd = [TOOLS + 'elf2nro' + EXE, elf, nro, f'--nacp={nacp}'] + ([f'--icon={icon}'] if icon else [])
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        sys.exit(r.stdout)
    return nro


def copy_if_changed(src, dst):
    if os.path.exists(dst) and os.path.getsize(dst) == os.path.getsize(src):
        with open(src, 'rb') as a, open(dst, 'rb') as b:
            if hashlib.sha1(a.read()).digest() == hashlib.sha1(b.read()).digest():
                return False
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copyfile(src, dst)
    return True


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('rom', nargs='?')
    ap.add_argument('--target', default='switch', choices=['switch', 'switch2'])
    ap.add_argument('--universal', action='store_true', help='the NRO with no game inside: it lists the .nds files of the card and runs them with the interpreter')
    ap.add_argument('--name', help='the folder name on the card (default: from the file name)')
    ap.add_argument('--sd', help='a card (or its folder) to lay the game out on')
    ap.add_argument('--work', default=os.path.join(os.environ.get('TEMP', '/tmp'), 'nxb-ds'))
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--no-jit', action='store_true', help='--universal: without the translator that runs on the console (port/ds/jit.cpp)')
    ap.add_argument('--prof', action='store_true', help='time the parts of each frame, in the log')
    ap.add_argument('--interp', action='store_true', help='leave the ARM9 to the interpreter (by default it is recompiled to C)')
    ap.add_argument('--calls', help="calls seen while the game ran (the PC runner's DS_TRACE), as more entries for the recompiler")
    ap.add_argument('--arm7', action='store_true', help='the ARM7 recompiled to C too (by default it is left to the interpreter)')
    ap.add_argument('--calls7', help="the ARM7's calls seen while the game ran (DS_TRACE's calls7.txt), with --arm7")
    a = ap.parse_args()
    if a.target == 'switch2':
        a.work = os.path.join(a.work, 'switch2')
    os.makedirs(a.work, exist_ok=True)
    set_target(a.target, a.work.replace('\\', '/'), a.jobs)
    if a.universal:
        name = 'toronja-loader-ds'
        work = os.path.join(a.work, name).replace('\\', '/')
        os.makedirs(work, exist_ok=True)
        objs = compile_all(work + '/build', name, a.jobs, ['-DDS_UNIVERSAL'] + ([] if a.no_jit else ['-DDS_JIT']) + (['-DDS_PROF'] if a.prof else []))
        nro = make_nro(work, name, link(work, name, objs), 'Toronja Loader DS', 'Olmectron', os.path.join(ROOT, 'tools', 'direct', 'icon.jpg'))
        print(f'{nro}: {os.path.getsize(nro) >> 10} KB')
        return
    if not a.rom:
        ap.error('the game, or --universal')
    info = header(a.rom)
    name = a.name or short_name(info, a.rom)
    lines = banner_title(info['banner']) or [info['title']]
    title = lines[0] if len(lines) < 3 else lines[0] + ' ' + lines[1]
    author = lines[-1] if len(lines) > 1 else '3ds-nx'
    print(f'{info["title"]} ({info["code"]}{", DSi" if info["dsi"] else ""}): "{title}", as {name}')
    work = os.path.join(a.work, name).replace('\\', '/')
    os.makedirs(work, exist_ok=True)
    prof = ['-DDS_PROF'] if a.prof else []
    if a.interp:
        objs = compile_all(os.path.join(a.work, '_runtime' + ('-prof' if a.prof else '')).replace('\\', '/'), name, a.jobs, prof)
    else:
        gen = recompile(a.rom, f'{work}/gen', a.calls, a.arm7, a.calls7)
        objs = compile_all(work + ('/prof' if a.prof else '/build'), name, a.jobs, prof, gen)
    elf = link(work, name, objs)
    icon = banner_icon(info['banner'], f'{work}/icon.jpg')
    nro = make_nro(work, name, elf, title, author, icon)
    print(f'{nro}: {os.path.getsize(nro) >> 10} KB')
    if a.sd:
        sd = a.sd if not re.fullmatch(r'[A-Za-z]:', a.sd) else a.sd + '/'
        copy_if_changed(nro, os.path.join(sd, 'switch', '3ds-nx', name + '.nro'))
        copy_if_changed(a.rom, os.path.join(sd, '3ds-nx', 'games', name, 'rom.nds'))
        print(f'laid out on {sd}: switch/3ds-nx/{name}.nro, 3ds-nx/games/{name}/rom.nds')


if __name__ == '__main__':
    main()
