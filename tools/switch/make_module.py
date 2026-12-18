"""A game's recompiled code in a file of its own, for the NRO with no game inside (build_switch.py --universal; docs/universal-nro.md).

  python tools/switch/make_module.py games/<game> --work <build folder> [--out code.nxm]

The objects are the ones a build of the game with the AArch64 backend left in <build folder>/<game>/code (build_switch.py); nothing is
compiled here but the stubs. The file goes to the card as 3ds-nx/games/<game>/code.nxm. port/switch/game_module.h has its format, and
the same file serves both consoles.
"""
import argparse
import glob
import os
import struct
import subprocess
import sys
import zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_switch as b  # noqa: E402

VERSION = 1
IMPORTS = ('rt_dispatch', 'rt_svc', 'rt_preempt', 'rt_undefined', 'rt_jmp_tail')
TABLE = ('guest_entries', 'guest_entry_count', 'guest_cros', 'guest_cro_count', 'guest_classes', 'guest_class_count', 'guest_has_static_module')


def interface_hash():
    """of cpu.h: the structures the module and the runtime share"""
    return zlib.crc32(open(b.RT + '/cpu.h', 'rb').read().replace(b'\r\n', b'\n'))


def stubs():
    """the runtime's functions, each a jump through the table the loader fills, and stand-ins for its two variables: the code reaches
    those through the GOT alone, where the loader puts the runtime's own addresses"""
    out = ['    .text']
    for k, n in enumerate(IMPORTS):
        out += [f'    .global {n}', f'    .type {n}, %function', f'{n}:', f'    adrp x16, nx_imports+{8 * k}',
                f'    ldr x16, [x16, :lo12:nx_imports+{8 * k}]', '    br x16']
    out += ['    .section .data.nx_table, "aw"', '    .balign 8', '    .global nx_table', 'nx_table:']
    for n in TABLE:
        out += [f'    .weak {n}', f'    .quad {n}']
    out += ['nx_imports: .fill %d, 8, 0' % len(IMPORTS), '    .fill 2, 8, 0',
            '    .global g_mem, rt_preempt_flag', 'g_mem: .quad 0', 'rt_preempt_flag: .quad 0', '']
    return '\n'.join(out)


LAYOUT = '''ENTRY(nx_table)
SECTIONS {
  . = 0;
  .text : { *(.text .text.*) }
  . = ALIGN(0x1000);
  .rodata : { *(.rodata .rodata.*) }
  .dynamic : { *(.dynamic) } .dynsym : { *(.dynsym) } .dynstr : { *(.dynstr) } .hash : { *(.hash .gnu.hash) }
  .rela.dyn : { *(.rela.*) } .relr.dyn : { *(.relr.dyn) }
  . = ALIGN(0x1000);
  .data : { *(.data.rel.ro .data.rel.ro.*) *(.data .data.*) }
  .got : { *(.got .got.plt) }
  .bss : { *(.bss .bss.* COMMON) }
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
'''


def fnv(data):
    """64-bit FNV-1a, as game_module.cpp has it"""
    h = 0xcbf29ce484222325
    for x in data:
        h = ((h ^ x) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return h


def run(cmd):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if r.returncode:
        sys.exit(f'{os.path.basename(cmd[0])} failed:\n' + r.stdout[-3000:])
    return r.stdout


def make(objs, code_bin, tmp, out):
    os.makedirs(tmp, exist_ok=True)
    at = f'{tmp}/module'
    open(at + '.s', 'w', newline='\n').write(stubs())
    open(at + '.ld', 'w', newline='\n').write(LAYOUT)
    open(at + '.rsp', 'w', newline='\n').write('\n'.join('"' + o.replace('\\', '/') + '"' for o in objs + [at + '.o']))
    run([b.A64 + 'gcc' + b.EXE, '-c', at + '.s', '-o', at + '.o'])
    # (--no-relax: the two variables must stay reached through the GOT)
    run([b.A64 + 'ld' + b.EXE, '-pie', '--no-dynamic-linker', '--no-relax', '-z', 'text', '-z', 'pack-relative-relocs', '-z', 'nodynamic-undefined-weak',
         '-T', at + '.ld', '-o', at + '.elf', '@' + at + '.rsp'])
    sec = {}
    for line in run([b.A64 + 'size' + b.EXE, '-A', '-d', at + '.elf']).splitlines():
        p = line.split()
        if len(p) == 3 and p[0].startswith('.'):
            sec[p[0]] = (int(p[2]), int(p[1]))
    if sec.get('.rela.dyn', (0, 0))[1]:
        sys.exit('the module has relocations the loader doesn\'t do (.rela.dyn)')
    sym = {}
    for line in run([b.A64 + 'nm' + b.EXE, at + '.elf']).splitlines():
        p = line.split()
        if len(p) == 3 and p[2] in ('nx_table', 'g_mem', 'rt_preempt_flag', 'guest_entries'):
            sym[p[2]] = int(p[0], 16)
    if 'guest_entries' not in sym:
        sys.exit('no table of functions among the objects')
    run([b.A64 + 'objcopy' + b.EXE, '-O', 'binary', at + '.elf', at + '.img'])
    img = bytearray(open(at + '.img', 'rb').read())
    end = max(a + n for a, n in sec.values() if a or n)
    img += bytes(((max(end, len(img)) + 0xFFF) & ~0xFFF) - len(img))
    got, got_size = sec['.got']
    slots = {}
    for k in range(got, got + got_size, 8):
        v = struct.unpack_from('<Q', img, k)[0]
        for n in ('g_mem', 'rt_preempt_flag'):
            if v == sym[n]:
                if n in slots:
                    sys.exit(f'two places hold the address of {n}')
                slots[n] = k
    if len(slots) != 2:
        sys.exit('the module doesn\'t reach g_mem and rt_preempt_flag through the GOT')
    table = sym['nx_table']
    struct.pack_into('<QQ', img, table + 8 * (len(TABLE) + len(IMPORTS)), slots['g_mem'], slots['rt_preempt_flag'])
    text, data_at = (sec['.text'][1] + 0xFFF) & ~0xFFF, sec['.data'][0]
    code = open(code_bin, 'rb').read()
    head = struct.pack('<8sIIQQQQQQQQ', b'3DSNXMOD', VERSION, interface_hash(), len(img), text, data_at, sec['.relr.dyn'][0], sec['.relr.dyn'][1],
                       table, len(code), fnv(code))
    with open(out, 'wb') as f:
        f.write(head.ljust(0x1000, b'\0') + img)
    for x in ('.elf', '.img'):
        os.remove(at + x)
    print(f'{out}: {os.path.getsize(out) / 1e6:.1f} MB (code {text / 1e6:.1f}, read-only {(data_at - text) / 1e6:.1f}, data {(len(img) - data_at) / 1e6:.1f})')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('game', help='the game folder: games/<name>')
    ap.add_argument('--work', default=b.WORK, help="the build's folder for this game")
    ap.add_argument('--out', help='default: <work>/<game>/code.nxm')
    a = ap.parse_args()
    game = os.path.abspath(a.game).replace('\\', '/')
    tmp = f'{os.path.abspath(a.work)}/{os.path.basename(game)}'.replace('\\', '/')
    objs = sorted(glob.glob(tmp + '/code/*.o'))
    if not objs:
        sys.exit(f'no objects in {tmp}/code: build the game first (tools/switch/build_switch.py)')
    make(objs, game + '/code.bin', tmp + '/module', os.path.abspath(a.out) if a.out else tmp + '/code.nxm')


if __name__ == '__main__':
    main()
