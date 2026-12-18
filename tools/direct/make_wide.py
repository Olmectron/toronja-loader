"""The 16:9 patches the NRO with no game inside carries (port/direct/wide_patches.h), from the build tool's own list
(tools/switch/wide_patches.json: tools/switch/wide.py says what an entry is). Run again when that list changes:

    python tools/direct/make_wide.py [<wide_patches.json>]
"""
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'tools', 'switch', 'wide_patches.json')
    with open(src, encoding='utf-8') as f:
        known = json.load(f)
    out = ['// Made by tools/direct/make_wide.py from tools/switch/wide_patches.json: do not edit. An entry names no game: a hash of the',
           '// title id it is for, the words it changes with what each held before, and a checksum of the code beside them.',
           'struct WideWord {', '    u32 at, was, now;', '};', 'struct WidePatch {', '    const char *game;', '    u32 around;',
           '    const WideWord *words;', '    int count;', '};']
    for i, e in enumerate(known):
        out.append(f'static const WideWord k_wide_words_{i}[] = {{' + ', '.join(f'{{0x{a}, 0x{o}, 0x{n}}}' for a, o, n in e['words']) + '};')
    out.append('static const WidePatch k_wide_patches[] = {')
    for i, e in enumerate(known):
        out.append(f'    {{"{e["game"]}", 0x{e["around"]}, k_wide_words_{i}, {len(e["words"])}}},')
    out.append('};')
    with open(os.path.join(ROOT, 'port', 'direct', 'wide_patches.h'), 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(out) + '\n')
    print(f'{len(known)} patches')


if __name__ == '__main__':
    main()
