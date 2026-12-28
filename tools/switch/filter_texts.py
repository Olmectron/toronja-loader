"""The picture filters' texts (port/filters/*.glsl and the readme) as a header of C strings, filter_texts.h, for port/filters/filters.h"""
import glob, os

HERE = os.path.abspath(os.path.dirname(__file__) + '/../../port/filters').replace('\\', '/')


def files():
    return sorted(glob.glob(HERE + '/*.glsl'), key=os.path.basename)


def write(folder):
    text = lambda p: open(p, encoding='utf-8').read()
    lines = ['// made by tools/switch/filter_texts.py from port/filters', 'static const struct { const char *file, *text; } filter_texts[] = {']
    lines += [f'{{"{os.path.basename(p)}", R"GLSL({text(p)})GLSL"}},' for p in files()]
    out = '\n'.join(lines + ['};', f'static const char filter_readme[] = R"TEXT({text(HERE + "/readme.txt")})TEXT";', ''])
    path = folder + '/filter_texts.h'
    if not os.path.exists(path) or open(path, encoding='utf-8').read() != out:
        os.makedirs(folder, exist_ok=True)
        open(path, 'w', encoding='utf-8', newline='\n').write(out)
    return path
