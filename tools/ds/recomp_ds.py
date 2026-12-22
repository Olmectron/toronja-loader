"""A DS game's ARM9 program as C, through the 3DS recompiler in its DS mode (RECOMP_DS).

    python tools/ds/recomp_ds.py <game.nds> <out dir> [calls.txt] [--arm7 [--calls7=calls7.txt]]

The program comes from the card's ARM9 binary as the game itself unpacks it at its start: the part packed with the BIOS's
backward LZ unpacked (its ModuleParams say where it ends), then the autoload blocks copied where they run (the ITCM's code, and the
main RAM's past the static part). calls.txt: addresses the program called while it ran (the PC runner's DS_TRACE=<dir>,
port/ds/pc/main.cpp), which become functions too.

The program's code: the static part and its ITCM, and each overlay on its own. The ARM7's program too (arm7_image), as C with names of
its own (a7_..., cpu7.h); calls7.txt: the ARM7's calls seen while the game ran (DS_TRACE's calls7.txt).
"""
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
os.environ['RECOMP_DS'] = '1'  # (before the recompiler is imported: arm.py reads it)
sys.path.insert(0, os.path.join(ROOT, 'third_party', '3dsrecomp', 'tools'))

from recomp import gen  # noqa: E402
from recomp.image import Image, Segment  # noqa: E402

MAIN, ITCM, ITCM_SIZE = 0x02000000, 0x01FF8000, 0x8000


def module_params(code):
    """the static program's ModuleParams: found by the SDK's magic words at their end (0xDEC00621 0x2106C0DE)"""
    at = code.find(struct.pack('<II', 0xDEC00621, 0x2106C0DE))
    if at < 0:
        return None
    vals = struct.unpack_from('<7I', code, at - 0x1C)
    keys = ('autoload_list', 'autoload_list_end', 'autoload_start', 'bss_start', 'bss_end', 'compressed_end', 'sdk_version')
    return dict(zip(keys, vals))


def blz_unpack(data):
    """the BIOS's backward LZ: the packed part is at the end, read from its end backwards; its footer gives the lengths"""
    top = struct.unpack_from('<I', data, len(data) - 8)[0]
    extra = struct.unpack_from('<I', data, len(data) - 4)[0]
    hdr, enc = top >> 24, top & 0xFFFFFF
    out = bytearray(data) + bytearray(extra)
    src, dst, stop = len(data) - hdr, len(data) + extra, len(data) - enc
    while src > stop:
        src -= 1
        flags = out[src]
        for _ in range(8):
            if src <= stop:
                break
            if flags & 0x80:
                hi, lo = out[src - 1], out[src - 2]
                src -= 2
                n, disp = (hi >> 4) + 3, (((hi & 15) << 8) | lo) + 3
                for _ in range(n):
                    dst -= 1
                    out[dst] = out[dst + disp]
            else:
                src -= 1
                dst -= 1
                out[dst] = out[src]
            flags = (flags << 1) & 0xFF
    return bytes(out)


def ds_image(rom_path):
    rom = open(rom_path, 'rb').read()
    off, entry, addr, size = struct.unpack_from('<4I', rom, 0x20)
    code = rom[off:off + size]
    mp = module_params(code)
    if not mp:
        raise SystemExit('no ModuleParams in the ARM9 binary')
    if mp['compressed_end']:
        n = mp['compressed_end'] - addr
        code = blz_unpack(code[:n]) + code[n:]
        print('unpacked: %d bytes from %d' % (len(code), n))
    # the autoload list: (destination, size, .bss size) for each block, packed one after another from autoload_start
    main = bytearray(code)
    itcm = bytearray(ITCM_SIZE)
    end = mp['autoload_start']
    src = mp['autoload_start'] - addr
    for o in range(mp['autoload_list'] - addr, mp['autoload_list_end'] - addr, 12):
        dst, n, bss = struct.unpack_from('<3I', code, o)
        block = code[src:src + n]
        src += n
        if ITCM <= dst < ITCM + ITCM_SIZE:
            itcm[dst - ITCM:dst - ITCM + n] = block
        elif MAIN <= dst < MAIN + 0x400000:
            k = dst - addr
            if len(main) < k + n:
                main += bytes(k + n - len(main))
            main[k:k + n] = block
            if n:
                end = max(end, dst + n)
        print('  autoload %08x: %x bytes (+%x .bss)' % (dst, n, bss))
    print('static program %08x-%08x, entry %08x' % (addr, end, entry))
    img = Image.__new__(Image)
    img.info = {}
    text = Segment('text', addr, bytearray(main[:end - addr]), end - addr, False)
    itc = Segment('itcm', ITCM, itcm, ITCM_SIZE, False)
    img.text = text
    img.segments = [itc, text]
    img.texts = [itc, text]
    img.entry = entry
    img.volatile = set()
    img.extra_entries = []
    img.cros = None
    img.index()
    for s in img.segments:
        s.data = bytes(s.data)
    return img


def arm7_image(rom_path):
    """the ARM7's program, laid out where it runs. Its start code copies the rest of the binary to where it runs, block by block (the
    ARM7's WRAM, and the top of main RAM), from a list like the ARM9's autoload list; three words of the start code's give the list,
    its end, and where the blocks begin in the binary (found by their shape: the blocks' sizes add up to the list's place)."""
    rom = open(rom_path, 'rb').read()
    off, entry, addr, size = struct.unpack_from('<4I', rom, 0x30)
    code = rom[off:off + size]
    found = None
    for i in range(0, min(0x800, len(code) - 12), 4):
        lst, end, start = struct.unpack_from('<3I', code, i)
        if not (addr <= start < lst < end <= addr + len(code) and (end - lst) % 12 == 0):
            continue
        blocks = [struct.unpack_from('<3I', code, o - addr) for o in range(lst, end, 12)]
        if start + sum(n for _, n, _ in blocks) == lst:
            found = (start, blocks)
            break
    segs = []
    if found:
        start, blocks = found
        segs.append(Segment('start', addr, code[:start - addr], start - addr, False))
        src = start - addr
        for k, (dst, n, bss) in enumerate(blocks):
            segs.append(Segment('arm7_%d' % k, dst, code[src:src + n], n, False))
            print('  ARM7 block %08x: %x bytes (+%x .bss)' % (dst, n, bss))
            src += n
    else:  # (no list: the binary runs where it is loaded)
        segs.append(Segment('start', addr, code, len(code), False))
        print('  ARM7: no copy list; the binary as loaded')
    img = Image.__new__(Image)
    img.info = {}
    img.text = segs[0]
    img.segments = list(segs)
    img.texts = list(segs)
    img.entry = entry
    img.volatile = set()
    img.extra_entries = []
    img.cros = None
    img.index()
    return img


# The ARM7's C: its own names (a7_..., its table guest7_entries) and its own runtime calls and page table (rt7_..., ds7_pt), so that
# both processors' programs link into one NRO. cpu7.h is cpu.h with these names; the ARM7's files include it (through guest7.h).
ARM7_NAMES = ['rt_ticks', 'rt_preempt', 'rt_dispatch', 'rt_interp1', 'rt_interp_until', 'rt_svc', 'rt_undefined', 'rt_preempt_flag',
              'ds_pt', 'ds_rd_slow', 'ds_wr_slow', 'guest_entries', 'guest_entry_count']


def recompile_arm7(rom, out, calls7):
    img = arm7_image(rom)
    an = gen.Analyzer(img)
    n = 0
    for a in calls7:
        if img.in_text(a & ~1):
            an.extra.add(a)
            n += 1
    sub = os.path.join(out, '_arm7')
    import contextlib
    import io
    with contextlib.redirect_stdout(io.StringIO()):
        keys = an.discover()
        em = gen.Emitter(an, sub)
        em.safe_ranges = gen.whole_pieces(an, keys, [])
        files = em.run(keys, None)
    pre = r'\1a7_\2'
    for f in os.listdir(out):
        if f.startswith('a7_'):
            os.remove(os.path.join(out, f))
    for i, path in enumerate(f for f in files if os.path.basename(f).startswith('code_')):
        src = _NAME.sub(pre, open(path).read()).replace('#include "guest.h"', '#include "guest7.h"').replace('#include "cpu.h"',
                                                                                                         '#include "cpu7.h"')
        with open(os.path.join(out, 'a7_code_%03d.c' % i), 'w', newline='\n') as f:
            f.write(src)
    for name, to in (('table.c', 'a7_table.c'), ('guest.h', 'guest7.h')):
        src = _NAME.sub(pre, open(os.path.join(sub, name)).read())
        src = src.replace('#include "guest.h"', '#include "guest7.h"').replace('#include "cpu.h"', '#include "cpu7.h"')
        with open(os.path.join(out, to), 'w', newline='\n') as f:
            f.write(src)
    for f in os.listdir(sub):
        os.remove(os.path.join(sub, f))
    os.rmdir(sub)
    cpu = open(os.path.join(out, 'cpu.h'), encoding='utf-8').read()
    defs = ''.join('#define %s %s\n' % (k, k.replace('rt_', 'rt7_', 1).replace('ds_', 'ds7_', 1).replace('guest_', 'guest7_', 1))
                   for k in ARM7_NAMES)
    with open(os.path.join(out, 'cpu7.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('// the ARM7\'s: cpu.h with its own names (recomp_ds.py, ARM7_NAMES)\n' + defs + cpu)
    print('ARM7: calls seen %d, functions: %d, entries: %d, undefined instructions: %d' % (n, len(keys), len(em.entries),
                                                                                       len(em.undefined)))
    if em.undefined:
        from collections import Counter
        for k, v in Counter(nm for _, _, nm in em.undefined).most_common(10):
            print('   %5d %s' % (v, k))


def overlays(rom_path):
    """the ARM9's overlays, from the card's overlay table and file table: (id, address, code, .bss size, its static initializers)"""
    rom = open(rom_path, 'rb').read()
    ovt, ovt_size, fat = struct.unpack_from('<II', rom, 0x50) + (struct.unpack_from('<I', rom, 0x48)[0],)
    out = []
    for i in range(ovt_size // 32):
        oid, ram, size, bss, s0, s1, fid, flags = struct.unpack_from('<8I', rom, ovt + i * 32)
        start, end = struct.unpack_from('<II', rom, fat + fid * 8)
        data = rom[start:end]
        if flags & 0x1000000:
            n = flags & 0xFFFFFF or len(data)
            data = blz_unpack(data[:n]) + data[n:]
        data = data[:size] if len(data) >= size else data + bytes(size - len(data))
        inits = []
        for a in range(s0, s1, 4):
            if ram <= a < ram + size - 3:
                p = struct.unpack_from('<I', data, a - ram)[0]
                if ram <= (p & ~1) < ram + size:
                    inits.append(p)
        out.append((oid, ram, bytes(data), bss, inits))
    return out


def first_function(ram, data):
    """where an overlay with no static initializers has code: its first push of lr (ARM stmdb sp!, {.., lr}, or Thumb push {.., lr})"""
    for o in range(0, len(data) - 3, 2):
        h = struct.unpack_from('<H', data, o)[0]
        if not o & 3 and struct.unpack_from('<I', data, o)[0] & 0xFFFF4000 == 0xE92D4000:
            return ram + o
        if h & 0xFF00 == 0xB500:
            return ram + o + 1
    return None


def overlay_image(ram, data, inits):
    entry = inits[0] if inits else first_function(ram, data)
    if entry is None:
        return None
    img = Image.__new__(Image)
    img.info = {}
    text = Segment('text', ram, data, len(data), False)
    img.text = text
    img.segments = [text]
    img.texts = [text]
    img.entry = entry
    img.volatile = set()
    img.extra_entries = list(inits)
    img.cros = None
    img.index()
    return img


_NAME = re.compile(r'\b([ft])_([0-9a-f]{8})\b')
_ROW = re.compile(r'\{0x([0-9a-f]+)u, (\w+), (-?\d+)\},')


def recompile_overlay(job):
    """one overlay as C, its own: its functions are o<id>_..., its table ov<id>_entries, with two words of each entry's code to check
    that the overlay is the one in memory before it runs (others are loaded at the same address). Calls out of it go through the
    dispatcher, so what it names is all its own."""
    oid, ram, data, bss, inits, extra, out = job
    sub = os.path.join(out, '_ov%03d' % oid)
    img = overlay_image(ram, data, inits)
    if img is None:
        return None
    an = gen.Analyzer(img)
    for a in extra:
        if img.in_text(a & ~1):
            an.extra.add(a)
    import contextlib
    import io
    with contextlib.redirect_stdout(io.StringIO()):
        keys = an.discover()
        em = gen.Emitter(an, sub)
        em.safe_ranges = gen.whole_pieces(an, keys, [])
        files = em.run(keys, None)
    pre = r'\1o%d_\2' % oid
    names = []
    for i, path in enumerate(f for f in files if os.path.basename(f).startswith('code_')):
        src = _NAME.sub(pre, open(path).read())
        dst = os.path.join(out, 'ov%03d_%02d.c' % (oid, i))
        with open(dst, 'w', newline='\n') as f:
            f.write(src)
        names.append(os.path.basename(dst))
    rows = _ROW.findall(_NAME.sub(pre, open(os.path.join(sub, 'table.c')).read()))
    word = lambda a: struct.unpack_from('<I', data, a - ram)[0] if ram <= a <= ram + len(data) - 4 else 0
    lines = ['#include "cpu.h"', '']
    lines += ['void %s(CPU *c, u32 entry);' % n for n in sorted({fn for _, fn, _ in rows})]
    lines += ['', 'const GuestEntry ov%d_entries[] = {' % oid]
    lines += ['  {0x%su, %s, %s},' % r for r in rows]
    lines += ['};', 'const u32 ov%d_sig[] = {' % oid]
    for a, _, _ in rows:
        at = int(a, 16) & ~1
        lines.append('  0x%08xu, 0x%08xu,' % (word(at), word(at + 4)))
    lines += ['};', '']
    with open(os.path.join(out, 'ov%03d_table.c' % oid), 'w', newline='\n') as f:
        f.write('\n'.join(lines))
    for f in os.listdir(sub):
        os.remove(os.path.join(sub, f))
    os.rmdir(sub)
    head = [word(ram + 4 * k) for k in range(8)]  # (its start: code, which the game doesn't change, unlike the .data at its end)
    return oid, ram, len(data), len(rows), len(keys), head, len(em.undefined)


def write_overlay_table(out, done):
    lines = ['#include "cpu.h"', '']
    for oid, ram, size, n, _, _, _ in done:
        lines.append('extern const GuestEntry ov%d_entries[]; extern const u32 ov%d_sig[];' % (oid, oid))
    lines += ['', 'const DsOverlay ds_overlays[] = {']
    for oid, ram, size, n, _, sample, _ in done:
        lines.append('  {%d, 0x%xu, 0x%xu, ov%d_entries, %d, ov%d_sig, {%s}},' % (oid, ram, size, oid, n, oid,
                                                                             ', '.join('0x%08xu' % w for w in sample)))
    lines += ['};', 'const u32 ds_overlay_count = %d;' % len(done), '']
    with open(os.path.join(out, 'overlays.c'), 'w', newline='\n') as f:
        f.write('\n'.join(lines))


DS_MEMORY = r'''// A DS's ARM9 (tools/ds/recomp_ds.py): memory through the emulator's page table, a host pointer for each 4 KB page (null: I/O and
// what isn't plain memory, done by the emulator). A word read from an address that isn't a multiple of 4 comes rotated, as on an ARMv5.
extern u8 **ds_pt;
u32 ds_rd_slow(u32 a, int size);
void ds_wr_slow(u32 a, u32 v, int size);
#define MEMBASE ((u8 *)0)
static inline u32 ds_rd8(u32 a) { u8 *p = ds_pt[a >> 12]; return __builtin_expect(p != 0, 1) ? p[a & 0xfff] : ds_rd_slow(a, 1); }
static inline u32 ds_rd16(u32 a) {
    u8 *p = ds_pt[a >> 12];
    u16 v;
    if (__builtin_expect(p != 0, 1)) memcpy(&v, p + (a & 0xffe), 2); else v = (u16)ds_rd_slow(a & ~1u, 2);
    return v;
}
static inline u32 ds_rd32(u32 a) {
    u8 *p = ds_pt[a >> 12];
    u32 v;
    if (__builtin_expect(p != 0, 1)) memcpy(&v, p + (a & 0xffc), 4); else v = ds_rd_slow(a & ~3u, 4);
    const u32 n = (a & 3) * 8;
    return n ? (v >> n) | (v << (32 - n)) : v;
}
static inline void ds_wr8(u32 a, u32 v) { u8 *p = ds_pt[a >> 12]; if (__builtin_expect(p != 0, 1)) p[a & 0xfff] = (u8)v; else ds_wr_slow(a, v & 0xff, 1); }
static inline void ds_wr16(u32 a, u32 v) {
    u8 *p = ds_pt[a >> 12];
    u16 h = (u16)v;
    if (__builtin_expect(p != 0, 1)) memcpy(p + (a & 0xffe), &h, 2); else ds_wr_slow(a & ~1u, h, 2);
}
static inline void ds_wr32(u32 a, u32 v) { u8 *p = ds_pt[a >> 12]; if (__builtin_expect(p != 0, 1)) memcpy(p + (a & 0xffc), &v, 4); else ds_wr_slow(a & ~3u, v, 4); }
#define RD8(a) ds_rd8((u32)(a))
#define RD16(a) ds_rd16((u32)(a))
#define RD32(a) ds_rd32((u32)(a))
#define WR8(a, v) ds_wr8((u32)(a), (u32)(v))
#define WR16(a, v) ds_wr16((u32)(a), (u32)(v))
#define WR32(a, v) ds_wr32((u32)(a), (u32)(v))
'''

DS_RUNTIME = r'''void rt_undefined(CPU *c, u32 addr, u32 word);
// A DS's ARM9: the program keeps the time. Each time round a loop takes RT_LOOP_COST of the system's cycles from rt_ticks; when they
// run out, rt_preempt lets the rest of the machine catch up and takes an interrupt. What needs another mode (mrs, msr, the CP15, an
// exception's return) is done by the emulator's interpreter: one instruction (rt_interp1), or on until the function returns (rt_interp_until).
extern int rt_ticks;
#define RT_LOOP_COST 4
void rt_interp1(CPU *c, u32 addr, u32 word);
void rt_interp_until(CPU *c, u32 addr, u32 stop);
// an overlay's code (recomp_ds.py): its entries, two words of each entry's code and eight of its start, to tell it from the others
// loaded at the same address
typedef struct {
    u32 id, ram, size;
    const GuestEntry *entries;
    u32 count;
    const u32 *sig;
    u32 head[8];
} DsOverlay;
'''


def write_cpu_h(out):
    """runtime/cpu.h with the DS's memory and runtime calls"""
    src = open(os.path.join(ROOT, 'third_party', '3dsrecomp', 'runtime', 'cpu.h'), encoding='utf-8').read()
    a = src.index('extern u8 *g_mem;')
    b = src.index('#define WR32(a, v)')
    b = src.index('\n', b) + 1
    # (the page table's helpers use memcpy and the types: they go after the typedefs, where the 3DS's macros were)
    src = src[:a] + DS_MEMORY + src[b:]
    src = src.replace('void rt_undefined(CPU *c, u32 addr, u32 word);\n', DS_RUNTIME, 1)
    with open(os.path.join(out, 'cpu.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write(src)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    with_overlays = '--no-overlays' not in sys.argv
    rom, out = args[0], args[1]
    calls = [int(line, 16) for line in open(args[2])] if len(args) > 2 else []
    os.makedirs(out, exist_ok=True)
    img = ds_image(rom)
    an = gen.Analyzer(img)
    if calls:
        n = 0
        for a in calls:
            if img.in_text(a & ~1):
                an.extra.add(a)
                n += 1
        print('calls seen in the program: %d' % n)
    keys = an.discover()
    em = gen.Emitter(an, out)
    em.safe_ranges = gen.whole_pieces(an, keys, [])
    files = em.run(keys, None)
    write_cpu_h(out)
    with open(os.path.join(out, 'funcs.txt'), 'w') as f:
        for k in keys:
            f.write('%x\n' % k)
    print('functions: %d, entries: %d, files: %d' % (len(keys), len(em.entries), len(files)))
    for k, v in sorted(em.stats.items()):
        print('  %s: %d' % (k, v))
    if em.undefined:
        from collections import Counter
        cnt = Counter(n for _, _, n in em.undefined)
        print('undefined instructions in reachable code: %d' % len(em.undefined))
        for k, v in cnt.most_common(20):
            print('   %5d %s' % (v, k))
    for f in os.listdir(out):
        if f.startswith('ov') and f.endswith('.c'):
            os.remove(os.path.join(out, f))
    done = []
    if with_overlays:
        jobs = [(oid, ram, data, bss, inits, calls, out) for oid, ram, data, bss, inits in overlays(rom)]
        from multiprocessing import Pool
        with Pool(os.cpu_count() or 4) as pool:
            done = sorted(d for d in pool.map(recompile_overlay, jobs, chunksize=1) if d)
        print('overlays: %d, functions: %d, entries: %d, undefined instructions: %d' % (
            len(done), sum(d[4] for d in done), sum(d[3] for d in done), sum(d[6] for d in done)))
    write_overlay_table(out, done)
    if '--arm7' in sys.argv:  # (the ARM7 as C too: not yet the default, until it has run on the console)
        c7 = next((a[len('--calls7='):] for a in sys.argv if a.startswith('--calls7=')), None)
        recompile_arm7(rom, out, [int(line, 16) for line in open(c7)] if c7 else [])


if __name__ == '__main__':
    main()
