"""The program of a game's icon in the HOME menu (port/direct/home.cpp), made once on the PC and kept in the repository:

    python tools/direct/make_home_template.py <nx-hbloader source>

port/direct/home_main.nso: nx-hbloader (ISC, its notice in home_hbloader.txt), which starts the NRO and the arguments written in two
places of it (k_path, k_args) instead of hbmenu. Its segments are left uncompressed and without hashes, so that the console only writes
its text over those places. port/direct/home_main.npdm: its permissions, an application's, with home_key.h's public key.
port/direct/home_key.h: the key that signs the program's file. It is nobody's secret: made here at random, only for the file to agree
with its own permissions; kept when it is there already.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))).replace('\\', '/')
OUT = ROOT + '/port/direct'
sys.path.insert(0, ROOT + '/tools/switch')
from make_forwarder import msys  # noqa: E402

PATH, ARGS = b'3ds-nx: the path of the NRO', b'3ds-nx: its arguments'


def lz4(d, size):
    out, i = bytearray(), 0
    while i < len(d):
        t = d[i]
        i += 1
        for lit in (True, False):
            n = t >> 4 if lit else t & 15
            if not lit:
                if i >= len(d):
                    break
                back = d[i] | d[i + 1] << 8
                i += 2
            if n == 15:
                while True:
                    n += d[i]
                    i += 1
                    if d[i - 1] != 255:
                        break
            if lit:
                out += d[i:i + n]
                i += n
            else:
                for _ in range(n + 4):
                    out.append(out[-back])
    assert len(out) == size
    return bytes(out)


def plain_nso(d):
    """the same program with nothing compressed"""
    h = bytearray(d[:0x100])
    flags = struct.unpack_from('<I', h, 12)[0]
    body, at = b'', 0x110
    struct.pack_into('<I', h, 0x1C, 0x100)  # (the module's name, empty)
    struct.pack_into('<I', h, 0x2C, 1)
    for k in range(3):
        off, _, size = struct.unpack_from('<III', h, 0x10 + 16 * k)
        packed = struct.unpack_from('<I', h, 0x60 + 4 * k)[0]
        seg = lz4(d[off:off + packed], size) if flags >> k & 1 else d[off:off + size]
        struct.pack_into('<I', h, 0x10 + 16 * k, at + len(body))
        struct.pack_into('<I', h, 0x60 + 4 * k, size)
        body += seg.ljust((size + 15) & ~15, b'\0')
    struct.pack_into('<I', h, 12, 0)
    h[0xA0:0x100] = bytes(0x60)
    return bytes(h) + bytes(16) + body


def main():
    src = os.path.abspath(sys.argv[1])
    work = tempfile.mkdtemp()
    hb = work + '/hbloader'
    shutil.copytree(src, hb, ignore=shutil.ignore_patterns('.git', 'build', '*.nso', '*.npdm', '*.elf', '*.nsp'))
    c = open(hb + '/source/main.c', encoding='utf-8').read()

    def r(a, b):
        nonlocal c
        assert c.count(a) == 1, 'nx-hbloader has changed: ' + a
        c = c.replace(a, b)
    r('#define DEFAULT_NRO "sdmc:/hbmenu.nro"\n', f'''// (3ds-nx: what it starts, written here by port/direct/home.cpp)
__attribute__((used)) volatile const char k_path[512] = "{PATH.decode()}";
__attribute__((used)) volatile const char k_args[1024] = "{ARGS.decode()}";
''')
    r('memcpy(g_nextNroPath, DEFAULT_NRO, sizeof(DEFAULT_NRO));', 'memcpy(g_nextNroPath, (const void *)k_path, sizeof k_path);')
    r('memcpy(g_nextArgv,    DEFAULT_NRO, sizeof(DEFAULT_NRO));', 'memcpy(g_nextArgv, (const void *)k_args, sizeof k_args);')
    open(hb + '/source/main.c', 'w', encoding='utf-8', newline='\n').write(c)
    t = open(hb + '/hbl.json', encoding='utf-8').read()
    assert t.count('"0x010000000000100D"') == 3
    t = t.replace('"0x010000000000100D"', '"0x01ff3d0000000000"').replace('"name": "hbloader"', '"name": "3ds-nx"')
    t, n = re.subn(r'("type":\s*"application_type",\s*"value":\s*)2', r'\g<1>1', t)  # (an application: make_forwarder.py has the why)
    assert n == 1
    open(hb + '/hbl.json', 'w', encoding='utf-8', newline='\n').write(t)
    print(msys('make 2>&1 | tail -3', hb.replace('\\', '/')).strip())
    find = lambda end: open(hb + '/' + next(f for f in os.listdir(hb) if f.endswith(end)), 'rb').read()

    key_h = OUT + '/home_key.h'
    if not os.path.isfile(key_h):
        from Cryptodome.PublicKey import RSA
        k = RSA.generate(2048)
        words = lambda v: ',\n    '.join(', '.join(f'0x{v >> 32 * i & 0xFFFFFFFF:08x}' for i in range(j, j + 8)) for j in range(0, 64, 8))
        open(key_h, 'w', newline='\n').write(
            '// Made by tools/direct/make_home_template.py: an RSA-2048 key of 3ds-nx\'s own, at random. It protects nothing: a HOME menu icon\'s\n'
            '// program is signed with it so that the file agrees with its own permissions (home_main.npdm has the public half). Words, low first\n'
            f'#pragma once\nstatic const unsigned k_home_n[64] = {{\n    {words(k.n)}}};\nstatic const unsigned k_home_d[64] = {{\n    {words(k.d)}}};\n')
    text = open(key_h).read()
    m = [int(x, 16) for x in re.findall(r'0x([0-9a-f]{8})', text)[:64]]
    modulus = sum(w << 32 * i for i, w in enumerate(m)).to_bytes(256, 'big')

    nso = plain_nso(find('.nso'))
    assert nso.count(PATH) == 1 and nso.count(ARGS) == 1
    npdm = bytearray(find('.npdm'))
    acid = struct.unpack_from('<I', npdm, 0x78)[0]
    npdm[acid + 0x100:acid + 0x200] = modulus
    open(OUT + '/home_main.nso', 'wb').write(nso)
    open(OUT + '/home_main.npdm', 'wb').write(npdm)
    shutil.copy(hb + '/LICENSE.md', OUT + '/home_hbloader.txt')
    shutil.rmtree(work, ignore_errors=True)
    print(len(nso), len(npdm))


main()
