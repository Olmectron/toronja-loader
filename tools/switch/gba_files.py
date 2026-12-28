"""What the Game Boy, Color and Advance side of Toronja Loader's NRO is made of (build_switch.py, gba_part): port/gba's sources, and its
shaders and filters compiled for the console it is for."""
import hashlib
import os
import subprocess
import sys

import build_ds as ds  # (the toolchain; its TARGET says which console)
import filter_texts

ROOT = ds.ROOT.replace('\\', '/')
SRC = f'{ROOT}/port/gba'


def sources():
    """[(file, its own options)]"""
    names = [f'{SRC}/{f}' for f in sorted(os.listdir(SRC)) if f.endswith('.cpp') and f != 'rec_none.cpp']
    names += [f'{SRC}/switch/{f}' for f in sorted(os.listdir(f'{SRC}/switch')) if f.endswith('.cpp')]
    out = [(s, ['-O3'] if s.endswith('/gba_arm.cpp') else []) for s in names]
    # (the wireless between consoles is the 3DS's; shim/rt.h is all it takes of that one's runtime)
    out.append((f'{ROOT}/port/switch/localplay_switch.cpp', [f'-I{SRC}/switch/shim', f'-I{ROOT}/third_party/3dsrecomp/runtime']))
    out.append((f'{ROOT}/port/switch/picture.cpp', []))
    return out


def shaders(work):
    """port/gba/switch/shaders/*.glsl as a C file of their .dksh bytes, <name> and <name>_size; and the program's own filters
    (port/filters/*.glsl, each between filter_head.txt and filter_tail.txt) as gbx_filters, in the order filter_texts.h has them"""
    sdir = f'{SRC}/switch/shaders'
    names = [(f'{sdir}/{f}', f[:-5]) for f in sorted(os.listdir(sdir)) if f.endswith('.glsl')]
    read = lambda p: open(p, encoding='utf-8').read()
    head, tail, flt = read(f'{sdir}/filter_head.txt'), read(f'{sdir}/filter_tail.txt'), filter_texts.files()
    key = hashlib.sha1('\0'.join([ds.TARGET, head, tail] + [read(p) for p in flt] + [b + read(p) for p, b in names]).encode()).hexdigest()
    out = f'{work}/gbx_shaders.c'
    if os.path.exists(out + '.key') and open(out + '.key').read() == key:
        return out
    lines = ['typedef unsigned char u8;', 'typedef unsigned int u32;']

    def compiled(path, base, stage):
        dksh = f'{work}/{base}.dksh'
        if ds.TARGET == 'switch2':
            import dk_shaders
            dk_shaders.TARGET = 'switch2'
            cmd = dk_shaders.uam2_command() + ['-s', stage, '-o', dk_shaders.host_path(dksh), dk_shaders.host_path(path)]
        else:
            cmd = [ds.TOOLS + 'uam' + ds.EXE, '-s', stage, '-o', dksh, path]
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        if r.returncode:
            sys.exit(f'{base}: the shader compiler failed:\n{r.stdout}')
        data = open(dksh, 'rb').read()
        lines.append('__attribute__((aligned(256))) const u8 %s[] = {%s};' % (base, ','.join(map(str, data))))
        return len(data)
    for path, base in names:
        lines.append('const u32 %s_size = %d;' % (base, compiled(path, base, 'vert' if base.endswith('_vsh') else 'frag')))
    table = []
    for i, f in enumerate(flt):
        whole = f'{work}/filter_{i}.glsl'
        open(whole, 'w', encoding='utf-8', newline='\n').write(head + read(f) + tail)
        table.append('{gbx_filter_%d, %d}' % (i, compiled(whole, f'gbx_filter_{i}', 'frag')))
    text = lambda name, t: 'const char %s[] = {%s};' % (name, ','.join(str(b if b < 128 else b - 256) for b in t.encode() + b'\0'))
    lines += ['typedef struct { const u8 *dksh; u32 size; } F;', 'const F gbx_filters[] = {%s};' % ', '.join(table),
              text('gbx_filter_head', head), text('gbx_filter_tail', tail)]
    open(out, 'w', newline='\n').write('\n'.join(lines) + '\n')
    open(out + '.key', 'w').write(key)
    return out
