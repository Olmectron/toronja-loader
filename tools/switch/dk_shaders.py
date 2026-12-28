"""Shaders for the deko3d build (build_switch.py --backend deko3d), compiled on the PC: deko3d compiles nothing on the console.

The console looks a shader up by the hash of its text in sdmc:/3ds-nx/dksh (<v|f>_<hash>.dksh). One it doesn't find it writes there as
<v|f>_<hash>.glsl, and draws meanwhile with the uber shader (a fragment state) or shades on the CPU (a vertex program): slower, but
nothing stops. This tool compiles those texts with uam (devkitPro's switch-tools) so the next start has them.

    python tools/switch/dk_shaders.py fixed                      the shaders every game needs, into port/switch/dksh (the build ships
                                                                 them; again whenever shadergen.cpp or shader_text.h changes)
    python tools/switch/dk_shaders.py compile <folder>           every .glsl in a folder that has no .dksh yet
    python tools/switch/dk_shaders.py sync --sd I:               the card's own folder (I:/3ds-nx/dksh)
    python tools/switch/dk_shaders.py sync --ftp 192.168.1.2:5000    the same over FTP (ftpd on the console)
    python tools/switch/dk_shaders.py pack --sd I:               the card's compiled shaders into pack.bin, which the console reads
                                                                 whole at start (sync and pregen with --sd do it too)
    python tools/switch/dk_shaders.py pregen games/<game> --sd I:    shaders the game hasn't asked for yet: the states its files
                                                                 say it draws (tools/tev_to_log.py, tools/fs_variants.py), set
                                                                 in what its runs on the console have met (the card's fs_keys.bin).
                                                                 --ftp host:port instead of --sd; --max N variants (2000)
    python tools/switch/dk_shaders.py prepare games/<game> [--sd I:]   every shader the game's files show, compiled here into the
                                                                 game's own pack, 3ds-nx/cache/<title id>/shaders.bin (build_switch.py
                                                                 --backend deko3d does it): with --sd onto the card, else into a
                                                                 folder laid out as the card is, to paste onto its root
    python tools/switch/dk_shaders.py install games/<game> --sd I:     what prepare compiled, onto a card, compiling nothing

Don't hand a folder of .dksh files (or a card's pack) to others: the vertex shaders are translations of the game's own shader
programs. Each person runs prepare on their own copy of the game; what can be shared is a list of keys, which holds no game code.
"""
import argparse
import concurrent.futures
import ftplib
import glob
import io
import os
import shutil
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))).replace('\\', '/')
DKP = (os.environ.get('DEVKITPRO') or ('C:/devkitPro' if os.name == 'nt' else '/opt/devkitpro')).replace('\\', '/')
if os.name == 'nt' and not os.path.isdir(DKP + '/tools') and os.path.isdir('C:/devkitPro'):  # (MSYS2's /opt/devkitpro, as Windows sees it)
    DKP = 'C:/devkitPro'
EXE = '.exe' if os.name == 'nt' else ''
STATIC = [] if sys.platform == 'darwin' else ['-static']  # (macOS links no static programs)
UAM = None  # uam_tool(): third_party/uam built for this PC (tools/switch/uam_host.cpp), not devkitPro's uam.exe
UAM_ID = None  # what it says it is (uam_id() in uam_lib.cpp)
FIXED = f'{ROOT}/port/switch/dksh'
CARD = '3ds-nx/dksh'
PACK = 'shaders'  # the game's own pack on the card: 3ds-nx/cache/<title id>/<PACK>.bin and .idx
TARGET = 'switch'


def set_target(target):
    """switch (the default): uam, deko3d's compiler, for the Switch's GPU. switch2: uam2 (github.com/ouncebrew/uam2), drako3d's, for the
    Switch 2's: the same shader texts, other machine code, so its own folders everywhere: port/switch/dksh2 (the fixed ones), the card's
    3ds-nx/dksh2 and the game's 3ds-nx/cache/<title id>/shaders2.bin (dkgl.cpp's DKGL_DRAKO), and its shared folder beside the build's"""
    global TARGET, FIXED, CARD, PACK, UAM, UAM_ID
    if target == TARGET:
        return
    if target not in ('switch', 'switch2'):
        sys.exit(f'dk_shaders: no target {target}')
    TARGET = target
    UAM = UAM_ID = None
    FIXED = f'{ROOT}/port/switch/' + ('dksh2' if target == 'switch2' else 'dksh')
    CARD = '3ds-nx/' + ('dksh2' if target == 'switch2' else 'dksh')
    PACK = 'shaders2' if target == 'switch2' else 'shaders'


# uam2 is built on Linux (Mesa's NAK: meson, Rust; README-3ds-nx.md in third_party/drako3d). On Windows it runs in WSL: `wsl -e uam2`,
# with the PC's paths as WSL sees them (C:/x is /mnt/c/x). THREEDS_NX_UAM2: its path (on Windows, inside WSL); THREEDS_NX_WSL: the
# distribution (else WSL's default one).
def uam2_command():
    exe = os.environ.get('THREEDS_NX_UAM2') or 'uam2'
    if os.name != 'nt':
        found = shutil.which(exe) if '/' not in exe else exe
        if not found:
            sys.exit('no uam2 (the Switch 2 shader compiler, github.com/ouncebrew/uam2) on this PC: build it and put it on the path, '
                     'or set THREEDS_NX_UAM2')
        return [found]
    distro = os.environ.get('THREEDS_NX_WSL')
    return ['wsl'] + (['-d', distro] if distro else []) + ['-e', exe]


def uam2_available():
    """uam2's version line when it runs on this PC (in WSL on Windows), else None: the Switch 2's drako3d renderer needs it"""
    cmd = uam2_command() if os.name == 'nt' or shutil.which(os.environ.get('THREEDS_NX_UAM2') or 'uam2') else None
    if not cmd:
        return None
    if os.name == 'nt' and not shutil.which('wsl'):
        return None
    try:
        r = subprocess.run(cmd + ['--version'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=60)
    except (OSError, subprocess.SubprocessError):
        return None
    line = next((l.strip() for l in r.stdout.replace('\0', '').splitlines() if l.strip()), '')
    return line.split('. Built')[0] if r.returncode == 0 and line.lower().startswith('uam2') else None


def host_path(p):
    """a path of this PC as the compiler sees it: on Windows, uam2 runs in WSL"""
    if TARGET != 'switch2':
        return os.path.abspath(p)  # (uam: the path as before)
    p = os.path.abspath(p).replace('\\', '/')
    if os.name == 'nt' and len(p) > 2 and p[1] == ':':
        return f'/mnt/{p[0].lower()}{p[2:]}'
    return p


def compile_one(glsl, dksh):
    """a .glsl to a .dksh; the stage is the name's first letter. Returns an error text, or None"""
    stage = {'v': 'vert', 'f': 'frag'}.get(os.path.basename(glsl)[0])
    if not stage:
        return f'{glsl}: the name says neither v_ (vertex) nor f_ (fragment)'
    tool = uam_tool()
    cmd = [tool, '-s', stage, '-o', dksh, glsl] if not isinstance(tool, list) else tool + ['-s', stage, '-o', host_path(dksh), host_path(glsl)]
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if r.returncode or not os.path.exists(dksh) or os.path.getsize(dksh) < 0x30:
        if os.path.exists(dksh):
            os.remove(dksh)
        return f'{os.path.basename(glsl)}:\n{r.stdout[-1500:]}'
    return None


def compile_folder(folder, jobs=4, shared=None):
    """every <v|f>_*.glsl without a .dksh beside it. Returns (compiled, failed). `shared`: a folder of .dksh kept for every game (a name
    is its text's hash, so one there is this text's): taken from there instead of compiled, and what's compiled here goes there too.
    Games share most fragment shaders (the same generator, the same few combiner setups)."""
    uam_tool()
    own_compiler(folder)
    packed = pack_names(folder)  # (a card's folder: what its pack holds has no file of its own any more, write_pack)
    todo = [g for g in sorted(glob.glob(f'{folder}/[vf]_*.glsl'))
            if not os.path.exists(g[:-5] + '.dksh') and os.path.basename(g)[:-5] + '.dksh' not in packed]
    if shared:
        os.makedirs(shared, exist_ok=True)
        own_compiler(shared)
        left = []
        for g in todo:
            have = os.path.join(shared, os.path.basename(g)[:-5] + '.dksh')
            if os.path.exists(have) and os.path.getsize(have) >= 0x30:
                shutil.copy2(have, g[:-5] + '.dksh')
            else:
                left.append(g)
        if len(left) < len(todo):
            print(f'  {len(todo) - len(left)} already compiled for another game', flush=True)
        todo = left
    done = failed = 0

    def one(g):
        err = compile_one(g, g[:-5] + '.dksh')
        if not err and shared:
            try:
                shutil.copy2(g[:-5] + '.dksh', os.path.join(shared, os.path.basename(g)[:-5] + '.dksh'))
            except OSError:
                pass
        return err
    # In batches, one uam process each (uam_host --batch): a process a shader spent most of the time starting processes. About
    # 4 batches a thread, so the threads end together; one that fails or stops on the way is compiled again a shader at a time.
    def batch(part):
        if not part:
            return []
        fd, lst = tempfile.mkstemp(suffix='.txt', prefix='uam_')
        with os.fdopen(fd, 'w', encoding='utf-8', newline='\n') as f:
            for g in part:
                stage = 'vert' if os.path.basename(g).startswith('v') else 'frag'
                f.write(f"{stage}\t{host_path(g)}\t{host_path(g[:-5] + '.dksh')}\n")
        try:
            tool = uam_tool()
            if isinstance(tool, list):
                # uam2 has no --batch of its own: one shell where it runs (one WSL start for the whole folder) hands the lines to
                # `jobs` uam2 at a time (xargs -P). 32 WSL starts, each a loop of its own, took twice as long (a large game's 7735 shaders,
                # 2026-12-16). (tr and -0: the BSD xargs of macOS has no -d.)
                each = ('st="${1%%"$T"*}"; r="${1#*"$T"}"; i="${r%%"$T"*}"; o="${r#*"$T"}"; '
                        '"$exe" -s "$st" -o "$o" "$i" >/dev/null 2>&1; true')
                loop = ('exe="$0"; T="$(printf \'\\t\')"; export exe T; '
                        'tr \'\\n\' \'\\0\' < "$1" | xargs -0 -n 1 -P "$2" sh -c \'%s\' sh' % each.replace("'", "'\\''"))
                exe = tool[-1]
                subprocess.run(tool[:-1] + ['sh', '-c', loop, exe, host_path(lst), str(jobs)], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, text=True, errors='replace')
            else:
                subprocess.run([tool, '--batch', lst], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        finally:
            os.remove(lst)
        made = []
        for g in part:
            d = g[:-5] + '.dksh'
            if os.path.exists(d) and os.path.getsize(d) >= 0x30:
                made.append(g)
                if shared:
                    try:
                        shutil.copy2(d, os.path.join(shared, os.path.basename(d)))
                    except OSError:
                        pass
        return made
    if isinstance(uam_tool(), list):  # (uam2: the one batch runs `jobs` at a time itself)
        made = set(batch(todo))
    else:
        n = max(1, min(len(todo), jobs * 4))
        parts = [todo[i::n] for i in range(n)]
        with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
            made = {g for part in ex.map(batch, parts) for g in part}
    done = len(made)
    for g in todo:
        if g in made:
            continue
        err = one(g)
        if err:
            failed += 1
            print(err, flush=True)
        else:
            done += 1
    return done, failed


def own_compiler(folder):
    """a folder of .dksh this PC keeps (a game's compiled shaders, the shared ones): emptied of every .dksh when another compiler made
    them (its uam_id.txt says another, or there is none: devkitPro's uam.exe, before 2026-12-06), then marked as this compiler's"""
    mark = os.path.join(folder, 'uam_id.txt')
    try:
        was = open(mark, encoding='utf-8').read().strip()
    except OSError:
        was = None
    if was == UAM_ID:
        return
    old = glob.glob(os.path.join(folder, '[vf]_*.dksh'))
    for d in old:
        os.remove(d)
    for f in glob.glob(os.path.join(folder, PREPARED)):
        os.remove(f)
    if old:
        print(f'  {len(old)} shaders in {folder} were made by another compiler ({was or "devkitPro uam"}): compiled again', flush=True)
    os.makedirs(folder, exist_ok=True)
    with open(mark, 'w', encoding='utf-8', newline='\r\n') as f:  # (CRLF, as Windows always wrote it: the same file on every PC)
        f.write(UAM_ID + '\n')


def card_folder(root):
    """the card's 3ds-nx/dksh under `root`, ready for this compiler's shaders: one another compiler filled (its uam_id.txt says another,
    or there is none) is moved aside whole to 3ds-nx/dksh-old-<n>, as dkgl.cpp does at start, so neither its pack.bin nor a loose
    .dksh is read again (the console's shaders made by uam's dual issue lost vertices: 2026-12-06). Nothing on the card is deleted."""
    uam_tool()
    folder = os.path.join(root, *CARD.split('/'))
    sub = CARD.split('/')[-1]
    mark = os.path.join(folder, 'uam_id.txt')
    try:
        was = open(mark, encoding='utf-8').read().strip()
    except OSError:
        was = None
    if was != UAM_ID and os.path.isdir(folder) and any(n.endswith(('.dksh', '.bin')) for n in os.listdir(folder)):
        n = 1
        while os.path.exists(os.path.join(root, '3ds-nx', f'{sub}-old-{n}')):
            n += 1
        os.rename(folder, os.path.join(root, '3ds-nx', f'{sub}-old-{n}'))
        print(f'  the card\'s {CARD} was made by another compiler ({was or "devkitPro uam"}): moved to 3ds-nx/{sub}-old-{n}', flush=True)
    os.makedirs(folder, exist_ok=True)
    if was != UAM_ID:
        with open(mark, 'w', encoding='utf-8', newline='\r\n') as f:
            f.write(UAM_ID + '\n')
    return folder


def uam_tool():
    """third_party/uam built for this PC with tools/switch/uam_host.cpp's command line, once, kept in TOOLS_CACHE until a source of
    theirs changes (about two minutes on 8 threads). Sets UAM and UAM_ID. The flags are the console build's (build_switch.py's
    uam_items) less what is the console's own, so both make the same bytes, which dkgl.cpp's compiler check needs."""
    global UAM, UAM_ID
    if UAM:
        return UAM
    if TARGET == 'switch2':  # uam2: a list, the command that runs it (uam2_command); its id from its version line
        cmd = uam2_command()
        try:
            r = subprocess.run(cmd + ['--version'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=120)
        except (OSError, subprocess.SubprocessError) as e:
            sys.exit(f'uam2 did not start ({" ".join(cmd)}): {e}')
        line = next((l.strip() for l in r.stdout.splitlines() if l.strip()), '')
        if r.returncode or 'uam2' not in line.lower():
            sys.exit(f'uam2 did not start ({" ".join(cmd)}): {r.stdout[-500:]}')
        UAM, UAM_ID = cmd, line.split('. Built')[0]  # ("uam2 0.1.0 (Mesa 26.3.0 NAK)": not its build date, which changes nothing it makes)
        return UAM
    import hashlib
    base = f'{ROOT}/third_party/uam'
    lines = [l.strip() for l in open(f'{base}/sources.txt') if l.strip() and not l.startswith('#')]
    incs = [f'-I{base}/{l[2:]}' for l in lines if l.startswith('-I')] + [f'-I{base}/source']
    srcs = [f'{base}/{l}' for l in lines if not l.startswith('-I')] + [f'{base}/source/uam_lib.cpp', f'{ROOT}/tools/switch/uam_host.cpp']
    common = ['-O2', '-g0', '-w', '-fsigned-char', '-DNDEBUG', '-DDESKTOP', '-D_USE_MATH_DEFINES', '-D_GNU_SOURCE', '-DHAVE_POSIX_MEMALIGN',
              '-DPACKAGE_STRING="uam 1.1.0"'] + incs
    h = hashlib.sha1('\0'.join(common).encode())
    for d, _, files in sorted(os.walk(base)):
        for f in sorted(files):
            if f.endswith(('.c', '.cpp', '.h', '.hpp', '.inc', '.txt')):
                h.update(f.encode())
                h.update(open(os.path.join(d, f), 'rb').read())
    h.update(open(f'{ROOT}/tools/switch/uam_host.cpp', 'rb').read())
    os.makedirs(TOOLS_CACHE, exist_ok=True)
    exe = os.path.join(TOOLS_CACHE, f'uam_{h.hexdigest()[:16]}{EXE}').replace('\\', '/')
    import build_lock  # (another build at the same time may be making it: build_lock.py)
    with build_lock.held(os.path.join(TOOLS_CACHE, 'uam.lock')):
        if not os.path.exists(exe):
            for old in glob.glob(os.path.join(TOOLS_CACHE, 'uam_*')):
                if os.path.isfile(old):
                    try:
                        os.remove(old)
                    except OSError:
                        pass
            work = tempfile.mkdtemp(prefix='uam_').replace('\\', '/')
            try:
                cc = host_compiler()
                print('  building uam for this PC (third_party/uam, once)', flush=True)

                def one(s):
                    o = f'{work}/' + os.path.relpath(s, ROOT).replace('\\', '_').replace('/', '_') + '.o'
                    std = ['-x', 'c++', '-std=gnu++17'] if s.endswith('.cpp') else ['-x', 'c', '-std=gnu99']
                    r = cc(std + common + ['-c', s, '-o', o], work)
                    return o, (r.stdout if r.returncode or not os.path.exists(o) else None)
                with concurrent.futures.ThreadPoolExecutor(8) as ex:
                    res = list(ex.map(one, srcs))
                bad = [e for _, e in res if e]
                if bad:
                    sys.exit('uam did not build for this PC:\n' + bad[0][-3000:])
                tmp = f'{work}/uam{EXE}'
                with open(f'{work}/objs.rsp', 'w') as f:  # (about 170 objects: too long a line for MSYS2's bash)
                    f.write(' '.join(os.path.basename(o) for o, _ in res))
                r = cc(['@objs.rsp'] + STATIC + ['-o', tmp], work)
                if r.returncode or not os.path.exists(tmp):
                    sys.exit('uam did not link for this PC:\n' + r.stdout[-3000:])
                shutil.copy2(tmp, exe)
            finally:
                shutil.rmtree(work, ignore_errors=True)
    r = subprocess.run([exe, '--id'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if r.returncode or not r.stdout.strip():
        sys.exit(f'{exe} --id failed: {r.stdout[-500:]}')
    UAM, UAM_ID = exe, r.stdout.strip()
    return UAM


def posix_compiler(path):
    """whether the compiler at path makes programs with the POSIX library the helper programs are written for: any off Windows;
    on Windows an MSYS2 or Cygwin one (what it says with -dumpmachine), not MinGW's nor MSVC's"""
    if os.name != 'nt':
        return True
    try:
        r = subprocess.run([path, '-dumpmachine'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace', timeout=20)
    except (OSError, subprocess.SubprocessError):
        return False
    return any(k in r.stdout.lower() for k in ('msys', 'cygwin'))


def host_compiler():
    """a C++ compiler for this PC: one on the path, or devkitPro's MSYS2 one. Returns a function (args, cwd) -> CompletedProcess"""
    bash = f'{DKP}/msys2/usr/bin/bash{EXE}'
    msys = os.path.exists(bash) and os.path.exists(f'{DKP}/msys2/usr/bin/g++{EXE}')
    # On Windows devkitPro's own comes first, and one on the path counts only if it is of the same kind (MSYS2, Cygwin): a MinGW or
    # MSVC one has no posix_memalign, and uam stopped at "'posix_memalign' was not declared in this scope" on a PC with MinGW on
    # its path and devkitPro's g++ installed (a user's report, 2026-12-10).
    for cc in ('g++', 'clang++', 'c++') if not (os.name == 'nt' and msys) else ():
        p = shutil.which(cc)
        if p and 'devkit' not in p.replace('\\', '/').lower() and posix_compiler(p):
            return lambda args, cwd: subprocess.run([p] + args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
    if msys or os.path.exists(bash):
        def run(args, cwd):
            line = 'g++ ' + ' '.join("'" + a.replace("'", "'\\''") + "'" for a in args)
            return subprocess.run([bash, '-lc', f"cd '{cwd}' && {line}"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        return run
    sys.exit('no C++ compiler for this PC (g++ or clang++ on the path, or devkitPro\'s MSYS2): the fixed shaders are made by a small program '
             'that runs here')


def cmd_fixed(_args):
    """port/switch/dksh: the shaders every game needs, their texts from tools/switch/fixed_shaders.cpp"""
    work = tempfile.mkdtemp(prefix='dksh_').replace('\\', '/')
    try:
        exe = f'{work}/fixed_shaders{EXE}'
        import filter_texts
        filter_texts.write(work)
        rt = f'{ROOT}/third_party/3dsrecomp/runtime'
        r = host_compiler()(['-std=gnu++20', '-O1', '-w', f'-I{ROOT}/port/wiiu', f'-I{ROOT}/port/switch', f'-I{rt}', f'-I{rt}/gpu', f'-I{ROOT}/port', f'-I{work}',
                             f'{ROOT}/tools/switch/fixed_shaders.cpp', f'{ROOT}/port/wiiu/shadergen.cpp', f'{ROOT}/port/wiiu/shaderkeys.cpp', '-o', exe], work)
        if r.returncode or not os.path.exists(exe):
            sys.exit('fixed_shaders.cpp did not build:\n' + r.stdout[-3000:])
        r = subprocess.run([exe, work], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        print(r.stdout, end='')
        if r.returncode:
            sys.exit('fixed_shaders failed')
        done, failed = compile_folder(work)
        if failed:
            sys.exit(f'{failed} of the fixed shaders did not compile')
        os.makedirs(FIXED, exist_ok=True)
        for old in glob.glob(f'{FIXED}/*.dksh') + glob.glob(f'{FIXED}/*.glsl'):
            os.remove(old)
        for f in glob.glob(f'{work}/*.dksh') + glob.glob(f'{work}/*.glsl'):  # (the texts too: what each .dksh is, readable)
            shutil.copy2(f, FIXED)
        print(f'{done} shaders compiled into {FIXED}')
    finally:
        shutil.rmtree(work, ignore_errors=True)


TOOLS_CACHE = os.environ.get('THREEDS_NX_TOOLS') or os.path.join(tempfile.gettempdir(), '3ds-nx-tools')


def cached_tool(name, args, work):
    """a helper program for this PC, built once and kept (TOOLS_CACHE) until its sources, a file they include or the compile line
    change: each prepare built both again, about a minute a game. Returns its path.
    The files are the sources on the compile line and every "..." or <...> include found under their folder or a -I folder, followed
    through (an #if around one is ignored: a file that might be read counts). Every header of the folders counted once, so a header
    no tool reads (the launch screen's) made every game's shaders again, 86 s for one (2026-12-07)."""
    import hashlib
    import re
    h = hashlib.sha1('\0'.join(args).encode())
    dirs = [a[2:] for a in args if a.startswith('-I')]
    todo = [a for a in args if a.endswith(('.cpp', '.c'))]
    seen = set()
    while todo:
        f = os.path.normpath(todo.pop())
        if f in seen or not os.path.isfile(f):
            continue
        seen.add(f)
        with open(f, 'rb') as fh:
            text = fh.read()
        for m in re.finditer(rb'^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]', text, re.M):
            inc = m.group(1).decode('utf-8', 'replace')  # (not `name`: that is the tool's, and the exe's)
            for d in [os.path.dirname(f)] + dirs:
                if os.path.isfile(os.path.join(d, inc)):
                    todo.append(os.path.join(d, inc))
                    break
    for f in sorted(seen):
        h.update(os.path.relpath(f, ROOT).replace('\\', '/').encode())
        with open(f, 'rb') as fh:
            h.update(fh.read())
    os.makedirs(TOOLS_CACHE, exist_ok=True)
    import build_lock  # (another build at the same time may be making this one: build_lock.py)
    with build_lock.held(os.path.join(TOOLS_CACHE, name + '.lock')):
        return cached_tool_locked(name, args, work, h)


def cached_tool_locked(name, args, work, h):
    exe = os.path.join(TOOLS_CACHE, f'{name}_{h.hexdigest()[:16]}{EXE}').replace('\\', '/')
    if os.path.exists(exe):
        return exe
    for old in glob.glob(os.path.join(TOOLS_CACHE, f'{name}_*')):  # (an older build's)
        try:
            os.remove(old)
        except OSError:
            pass
    tmp = f'{work}/{name}{EXE}'
    r = host_compiler()(args + ['-o', tmp], work)
    if r.returncode or not os.path.exists(tmp):
        sys.exit(f'{name}.cpp did not build:\n' + r.stdout[-3000:])
    shutil.copy2(tmp, exe)
    return exe


def build_fixed_tool(work):
    """tools/switch/fixed_shaders.cpp, built for this PC. Returns its path"""
    import filter_texts
    filter_texts.write(TOOLS_CACHE.replace('\\', '/') + '/filters')
    rt = f'{ROOT}/third_party/3dsrecomp/runtime'
    return cached_tool('fixed_shaders', ['-std=gnu++20', '-O1', '-w', f'-I{ROOT}/port/wiiu', f'-I{ROOT}/port/switch', f'-I{rt}', f'-I{rt}/gpu',
                                         f'-I{ROOT}/port', f'-I{TOOLS_CACHE}/filters'.replace('\\', '/'), f'{ROOT}/tools/switch/fixed_shaders.cpp', f'{ROOT}/port/wiiu/shadergen.cpp',
                                         f'{ROOT}/port/wiiu/shaderkeys.cpp'], work)


def cmd_pregen(args):
    """the fragment shaders of states no run has reached: made from the game's files and from what its runs did reach"""
    import json
    game = args.game.rstrip('/\\').replace('\\', '/')
    tid = json.load(open(f'{game}/info.json'))['program_id'].lower()
    logs = f'{game}/shader_logs'
    os.makedirs(logs, exist_ok=True)
    keys_card = f'3ds-nx/cache/{tid}/fs_keys.bin'
    ftp = card = None
    if args.sd:
        card = args.sd.rstrip('/\\') + os.sep
        src = os.path.join(card, keys_card.replace('/', os.sep))
        if not os.path.exists(src):
            sys.exit(f'no {src}: play the game with this build first (it lists there the states it meets)')
        shutil.copy2(src, f'{logs}/switch_fs.bin')
    elif args.ftp:
        host, _, port = args.ftp.partition(':')
        ftp = ftplib.FTP()
        ftp.connect(host, int(port or 5000), timeout=30)
        ftp.login()
        with open(f'{logs}/switch_fs.bin', 'wb') as f:
            ftp.retrbinary('RETR /' + keys_card, f.write)
        ftp.close()  # (the console's server drops a connection left idle: one for each step)
    else:
        sys.exit('pregen: --sd <drive> or --ftp <host[:port]>')
    tools = f'{ROOT}/tools'
    for cmd in ([sys.executable, f'{tools}/tev_to_log.py', game],
                [sys.executable, f'{tools}/fs_variants.py', f'{logs}/variants.bin', '--max', str(args.max), f'{logs}/switch_fs.bin']):
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        print(os.path.basename(cmd[1]) + ': ' + r.stdout.strip()[-600:], flush=True)
    work = tempfile.mkdtemp(prefix='dksh_').replace('\\', '/')
    try:
        exe = build_fixed_tool(work)
        out = f'{work}/out'
        os.makedirs(out)
        lists = [x for x in (f'{logs}/switch_fs.bin', f'{logs}/models_fs.bin', f'{logs}/variants.bin') if os.path.exists(x) and os.path.getsize(x)]
        r = subprocess.run([exe, 'keys', out] + lists, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        print(r.stdout.strip(), flush=True)
        if r.returncode:
            sys.exit('fixed_shaders keys failed')
        # only the ones the card doesn't have yet
        if ftp:
            ftp = ftplib.FTP()
            ftp.connect(host, int(port or 5000), timeout=30)
            ftp.login()
            ftp.cwd('/' + CARD)
            have = {os.path.basename(n) for n in ftp.nlst()}
            ftp.close()  # (the console's server drops a connection left idle while the shaders compile)
        else:
            have = set(os.listdir(card_folder(card))) | pack_names(card_folder(card))
        for g in glob.glob(f'{out}/f_*.glsl'):
            if os.path.basename(g)[:-5] + '.dksh' in have:
                os.remove(g)
        done, failed = compile_folder(out, jobs=8)
        sent = 0
        if args.no_send:
            size = sum(os.path.getsize(d) for d in glob.glob(f'{out}/*.dksh'))
            print(f'{done} compiled ({size >> 20} MB), {failed} failed; none sent (--no-send)')
            return 0
        if ftp:
            ftp = ftplib.FTP()
            ftp.connect(host, int(port or 5000), timeout=30)
            ftp.login()
            ftp.cwd('/' + CARD)
        if ftp:
            for d in sorted(glob.glob(f'{out}/*.dksh')):
                with open(d, 'rb') as f:
                    ftp.storbinary('STOR ' + os.path.basename(d), io.BytesIO(f.read()))
                sent += 1
        else:
            # into the card's pack straight from here: a file each filled the card's folder (FAT32: about 16000 names a folder, game K's
            # 18000 did, and the next game's and the console's own could not be written, 2026-12-08)
            sent = len(glob.glob(f'{out}/*.dksh'))
            write_pack(os.path.join(card, CARD.replace('/', os.sep)), more=out)
        print(f'{done} shaders the game had not asked for compiled, {sent} put on the card, {failed} failed')
    finally:
        shutil.rmtree(work, ignore_errors=True)
        if ftp:
            try:
                ftp.quit()
            except Exception:
                pass
    return 0


def pack_names(folder):
    """the <v|f>_<hash>.dksh names a card's pack.idx holds (a record of 24 bytes: the hash, 1 for a vertex shader, ...)"""
    import struct
    try:
        idx = open(os.path.join(folder, 'pack.idx'), 'rb').read()
    except OSError:
        return set()
    return {'%s_%016x.dksh' % ('v' if v else 'f', h) for h, v in (struct.unpack_from('<QI', idx, o) for o in range(0, len(idx) - 23, 24))}


def write_pack(folder, more=None):
    import build_lock  # (one card pack, every game's: two builds at once take turns, build_lock.py)
    os.makedirs(TOOLS_CACHE, exist_ok=True)
    with build_lock.held(os.path.join(TOOLS_CACHE, 'card_pack.lock')):
        return write_pack_locked(folder, more)


def write_pack_locked(folder, more=None):
    """the card's pack.bin and pack.idx, as dkgl.cpp's pack_add writes them (a record of 24 bytes: the hash, 1 for a vertex shader, the
    size, the place): what the pack holds already, the console's own compiles among it (they have no file of their own), and every
    <v|f>_<hash>.dksh in the card's folder and in `more`, a folder of the PC's. The console reads the pack whole at start and makes every
    shader in it then, where a shader in a file of its own is an open of the card (10 to 30 ms) the first time the game asks for it.
    Written beside and then renamed over the old one: a card pulled out halfway keeps the pack it had."""
    import struct
    entries = {}  # (hash, vertex) -> bytes
    old_bin, old_idx = os.path.join(folder, 'pack.bin'), os.path.join(folder, 'pack.idx')
    kept = 0
    if os.path.exists(old_bin) and os.path.exists(old_idx):
        data, idx = open(old_bin, 'rb').read(), open(old_idx, 'rb').read()
        for o in range(0, len(idx) - 23, 24):
            h, v, size, at = struct.unpack_from('<QIIQ', idx, o)
            blob = data[at:at + size]
            if len(blob) == size and size >= 0x30 and blob[:4] == b'DKSH':
                entries[(h, v)] = blob
                kept += 1
    in_old = set(entries)  # (what the card's pack already holds: its files are copies, removed below; first, for a full folder)
    added = 0
    for d in [folder] + ([more] if more else []):
        for f in sorted(glob.glob(os.path.join(d, '[vf]_*.dksh'))):
            name = os.path.basename(f)
            try:
                h = int(name[2:18], 16)
            except ValueError:
                continue
            blob = open(f, 'rb').read()
            if len(blob) < 0x30 or blob[:4] != b'DKSH':
                continue
            key = (h, 1 if name[0] == 'v' else 0)
            if key not in entries:
                added += 1
            entries[key] = blob
    def drop_loose(keys):
        n = 0
        # (and the text the console left for the PC to compile: with its shader in the pack it is never asked for again)
        for f in glob.glob(os.path.join(folder, '[vf]_*.dksh')) + glob.glob(os.path.join(folder, '[vf]_*.glsl')):
            name = os.path.basename(f)
            try:
                key = (int(name[2:18], 16), 1 if name[0] == 'v' else 0)
            except ValueError:
                continue
            if key in keys:
                try:
                    os.remove(f)
                    n += 1
                except OSError:
                    pass
        return n
    # the card's own files of shaders the pack holds: the console reads the pack whole at start and opens a shader's file only when the
    # pack hasn't it, so they are copies. Kept, they filled the folder (FAT32 holds about 16000 names in one), and not even pack.bin.new
    # could be made beside the old one (2026-12-08): those the old pack has go first, those only the new one has once it is written
    loose = drop_loose(in_old)
    tmp_bin, tmp_idx = old_bin + '.new', old_idx + '.new'
    at = 0
    with open(tmp_bin, 'wb') as b, open(tmp_idx, 'wb') as x:
        for (h, v), blob in sorted(entries.items()):
            b.write(blob)
            x.write(struct.pack('<QIIQ', h, v, len(blob), at))
            at += len(blob)
    os.replace(tmp_bin, old_bin)
    os.replace(tmp_idx, old_idx)
    loose += drop_loose(set(entries))
    print(f'pack: {len(entries)} shaders ({kept} it had, {added} new), {at >> 10} KB, in {folder}' +
          (f'; {loose} files of shaders it holds removed from the folder' if loose else ''))


def build_vertex_tool(work):
    """tools/switch/vertex_shaders.cpp, built for this PC with the console's own shader code. Returns its path"""
    rt = f'{ROOT}/third_party/3dsrecomp/runtime'
    return cached_tool('vertex_shaders', ['-std=gnu++20', '-O1', '-w', '-include', 'algorithm', f'-I{ROOT}/port/wiiu', f'-I{ROOT}/port/switch',
                                          f'-I{ROOT}/port', f'-I{rt}', f'-I{rt}/gpu', f'{ROOT}/tools/switch/vertex_shaders.cpp',
                                          f'{ROOT}/port/wiiu/shadergen.cpp', f'{ROOT}/port/wiiu/shaderkeys.cpp', f'{rt}/gpu/shader.cpp',
                                          f'{ROOT}/tools/win/shadergen_stubs.cpp'] + STATIC + ['-lpthread'], work)


PREPARED = 'prepared.json'  # in a game's folder of compiled shaders: what they were made from (prepare_inputs) and how many they are
MADE_HERE = ('dvlb.bin', 'models_fs.bin', 'variants.bin')  # the logs prepare's own steps write, from the others


def render_setting(game, key, default):
    """An int from the game's render.txt (games/<game>/render.txt, copied to the card beside its files)"""
    try:
        for line in open(os.path.join(game, 'render.txt'), encoding='utf-8', errors='replace'):
            k, _, v = line.partition('=')
            if k.strip() == key:
                return int(v.strip())
    except (OSError, ValueError):
        pass
    return default


def precise_position(game):
    """The form of the vertex shaders' position (dk_vertex_text.h's dk_precise) the game's render.txt chose: 1 "precise" (none
    said), 0 without, 2 exact another way"""
    v = render_setting(game, 'precise_position', 1)
    return v if v in (0, 1, 2) else 1


NOT_SHADER_INPUTS = ('functions.txt', 'version.txt', 'icon.bin', 'update_title.bin')  # code entries, and the Homebrew Menu's version, title and icon
NOT_PREPARE = ('write_game_pack', 'game_tid', 'install', 'card_folder', 'write_pack', 'default_out', 'read_pack', 'write_pack_files',
               'export_shaders', 'import_shaders', 'main', 'STUTTER_NOTE', 'SHARE_EXT')  # this file's parts that make no shader text


def source_of(path, leave_out=()):
    """what a script does, without its comments and layout (its syntax tree), less the top-level functions and names in leave_out"""
    import ast
    tree = ast.parse(open(path, 'rb').read())
    keep = []
    for node in tree.body:
        name = getattr(node, 'name', None) or next((t.id for t in getattr(node, 'targets', []) if isinstance(t, ast.Name)), None)
        if name in leave_out or (leave_out and name and name.startswith('cmd_')):
            continue
        keep.append(ast.dump(node))
    return '\n'.join(keep).encode()


def tool_scripts(names):
    """the scripts in tools/ that prepare runs, and the ones of tools/ they import, and so on"""
    import ast
    seen, todo = [], list(names)
    while todo:
        f = f'{ROOT}/tools/{todo.pop(0)}.py'
        if f in seen or not os.path.isfile(f):
            continue
        seen.append(f)
        for node in ast.walk(ast.parse(open(f, 'rb').read())):
            if isinstance(node, ast.Import):
                todo += [a.name for a in node.names]
            elif isinstance(node, ast.ImportFrom) and node.module and not node.level:
                todo.append(node.module)
    return sorted(seen)


def prepare_inputs(game, tid, card, max_variants, programs):
    """One hash of everything a game's shaders are made from: prepare makes the same texts from the same inputs (its steps go through
    sorted lists), so with the hash unchanged there is nothing for it to do. Finding that out took a build 35 to 160 seconds each
    time, most of it reading the whole romfs for shader programs and materials. In the hash:
    the game's files, by size and date (a romfs is gigabytes), but not NOT_SHADER_INPUTS (a new version text made every shader again);
    the logs of its runs, by content (switch_fs.bin among them: the card's fs_keys.bin, copied before this), but not the ones made here;
    the card's vs_<key>.glsl, by name, size and date (what its runs drew with: the card is slow to read);
    the tools: the scripts prepare runs and what they import from tools/, and this file less NOT_PREPARE, each as its syntax tree (a
    comment, or a change to how the pack is laid out, made every game's shaders again); the two helper programs (their names carry
    their sources' hash) and uam."""
    import hashlib
    h = hashlib.sha1()

    def add(*parts):
        for p in parts:
            h.update(str(p).encode('utf-8', 'replace') + b'\0')

    def stat(f):
        st = os.stat(f)
        return st.st_size, st.st_mtime_ns
    add('prepare 1', tid, max_variants, *[os.path.basename(p) for p in programs])
    for f in sorted(glob.glob(f'{game}/*') + glob.glob(f'{game}/exefs/*')):
        if os.path.isfile(f) and os.path.basename(f) not in NOT_SHADER_INPUTS:
            add(os.path.relpath(f, game).replace('\\', '/'), *stat(f))
    for f in sorted(glob.glob(f'{game}/shader_logs/*.bin')):
        if os.path.basename(f) not in MADE_HERE:
            add(os.path.basename(f))
            with open(f, 'rb') as fh:
                h.update(fh.read())
    if card:
        for f in sorted(glob.glob(os.path.join(card, '3ds-nx', 'cache', tid, 'vs_*.glsl'))):
            add(os.path.basename(f), *stat(f))
    for f in tool_scripts(['dvlb_to_log', 'tev_to_log', 'fs_variants']):
        add(os.path.basename(f))
        h.update(source_of(f))
    add('dk_shaders.py')
    h.update(source_of(os.path.abspath(__file__), NOT_PREPARE))
    if TARGET == 'switch2':
        uam_tool()
        add('uam2', UAM_ID)
    else:
        add('uam', uam_tool(), UAM_ID)
    return h.hexdigest()


def prepare(game, out, jobs=8, max_variants=2000, card=None):
    """every shader a game's files say it can draw with, compiled on this PC into `out` (kept between builds: only new texts compile):
    its vertex programs (tools/dvlb_to_log.py, then vertex_shaders.cpp for each set of their bools) and its fragment states (its
    models' materials, tools/tev_to_log.py, and lit variants of them, tools/fs_variants.py), as the console names them. With `card`
    (the SD's root), what that card's runs have met goes in too. Nothing is done when what they are made from is as it was the last
    time (prepare_inputs) and `out` still holds them all. Returns (shaders in out, compiled now, failed)"""
    import json
    game = game.rstrip('/\\').replace('\\', '/')
    tid = json.load(open(f'{game}/info.json'))['program_id'].lower()
    logs = f'{game}/shader_logs'
    os.makedirs(logs, exist_ok=True)
    os.makedirs(out, exist_ok=True)
    if card:
        met = os.path.join(card, '3ds-nx', 'cache', tid, 'fs_keys.bin')
        if os.path.exists(met):
            shutil.copy2(met, f'{logs}/switch_fs.bin')
    work = tempfile.mkdtemp(prefix='dksh_').replace('\\', '/')
    try:
        programs = [build_vertex_tool(work), build_fixed_tool(work)]
    finally:
        shutil.rmtree(work, ignore_errors=True)
    inputs = prepare_inputs(game, tid, card, max_variants, programs)
    note = f'{out}/{PREPARED}'
    try:
        was = json.load(open(note))
    except (OSError, ValueError):
        was = {}
    if was.get('inputs') == inputs and len(glob.glob(f'{out}/[vf]_*.dksh')) == was.get('shaders') == len(glob.glob(f'{out}/[vf]_*.glsl')):
        print(f"  the game's files, its runs' logs and the tools are as they were: its {was['shaders']} shaders are kept as they are", flush=True)
        return was['shaders'], 0, 0
    if os.path.exists(note):  # (until this run ends well, `out` is not what the note says)
        os.remove(note)
    tools = f'{ROOT}/tools'
    steps = [[sys.executable, f'{tools}/dvlb_to_log.py', game], [sys.executable, f'{tools}/tev_to_log.py', game]]
    for cmd in steps:
        r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        print('  ' + os.path.basename(cmd[1]) + ': ' + r.stdout.strip().splitlines()[-1][-300:] if r.stdout.strip() else '', flush=True)
    seen = [x for x in (f'{logs}/switch_fs.bin', f'{logs}/models_fs.bin') if os.path.exists(x) and os.path.getsize(x)]
    if seen:
        r = subprocess.run([sys.executable, f'{tools}/fs_variants.py', f'{logs}/variants.bin', '--max', str(max_variants)] + seen,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
        print('  fs_variants.py: ' + (r.stdout.strip().splitlines() or [''])[-1][-300:], flush=True)
    for old in glob.glob(f'{out}/*.glsl'):  # (this build's texts only: a shader of an older generator leaves with its text)
        os.remove(old)
    work = tempfile.mkdtemp(prefix='dksh_').replace('\\', '/')
    try:
        vexe = build_vertex_tool(work)
        dvlb = f'{logs}/dvlb.bin'
        if os.path.exists(dvlb):
            met_vs = os.path.join(card, '3ds-nx', 'cache', tid) if card else None  # (the card's vs_<key>.glsl: what its runs drew with)
            more = ['--card', met_vs] if met_vs and os.path.isdir(met_vs) else []
            # Both forms of the position, with "precise" and without (dk_vertex_text.h's dk_precise): the screen before the game can
            # choose either. The game's own choice (games/<game>/render.txt, which the console reads too) last: its vertex_keys.txt.
            # The third form (exact another way) only for a game whose render.txt asks for it (precise_test = 1, or chose it): each
            # form is about 2000 more shaders to compile.
            own = precise_position(game)
            forms = [1, 0] + ([2] if own == 2 or render_setting(game, 'precise_test', 0) else [])
            forms = [f for f in forms if f != own] + [own]
            flags = {1: [], 0: ['--imprecise'], 2: ['--exact-alt']}
            names = {1: 'with precise', 0: 'without precise', 2: 'exact another way'}
            for form in forms:
                r = subprocess.run([vexe, out] + more + flags[form] + [dvlb], stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, text=True, errors='replace')
                print(f'  vertex ({names[form]}): ' + r.stdout.strip()[-400:], flush=True)
        fexe = build_fixed_tool(work)
        lists = [x for x in (f'{logs}/switch_fs.bin', f'{logs}/models_fs.bin', f'{logs}/variants.bin') if os.path.exists(x) and os.path.getsize(x)]
        if lists:
            r = subprocess.run([fexe, 'keys', out] + lists, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors='replace')
            print('  fragment: ' + r.stdout.strip()[-400:], flush=True)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    texts = {os.path.basename(g)[:-5] for g in glob.glob(f'{out}/[vf]_*.glsl')}
    for d in glob.glob(f'{out}/[vf]_*.dksh'):
        if os.path.basename(d)[:-5] not in texts:
            os.remove(d)
    t0 = time.time()
    done, failed = compile_folder(out, jobs=jobs, shared=os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(out))), 'dksh_shared'))
    print(f'  {len(texts)} shaders for the game, {done} compiled now in {time.time() - t0:.0f} s, {failed} failed', flush=True)
    # (the logs made on the way are in the hash's inputs' folder but not in the hash: MADE_HERE)
    if not failed and len(glob.glob(f'{out}/[vf]_*.dksh')) == len(texts):
        with open(note, 'w') as f:
            json.dump({'inputs': inputs, 'shaders': len(texts)}, f)
    return len(texts), done, failed


def write_game_pack(out, folder):
    """the game's own pack, <folder>/shaders.bin and shaders.idx (pack.bin's records): every .dksh in `out`. dkgl.cpp reads it at start
    beside pack.bin and never writes it, so pasting it onto a card replaces only this game's: pack.bin keeps what the console compiled
    and every other game's. Written beside and renamed over the old one."""
    import struct
    os.makedirs(folder, exist_ok=True)
    entries = []
    # Opening each .dksh costs ~8 ms on Windows (one game's 11174: 95 s of a build, 2026-12-06), reading them almost nothing: what the last
    # pack read is kept in `out`/packed.bin with each file's size and date (packed.idx), and only a file whose size or date changed is
    # opened again. scandir gives both without opening anything.
    cache_b, cache_x = os.path.join(out, 'packed.bin'), os.path.join(out, 'packed.idx')
    old = {}
    try:
        with open(cache_b, 'rb') as fb, open(cache_x, 'r') as fx:
            data = fb.read()
            for line in fx:
                n, size, mtime, at = line.split()
                old[n] = (int(size), int(mtime), data[int(at):int(at) + int(size)])
    except (OSError, ValueError):
        old = {}
    files = sorted((e for e in os.scandir(out) if e.name[:2] in ('v_', 'f_') and e.name.endswith('.dksh')), key=lambda e: e.name)
    cache, opened = [], 0
    for e in files:
        name = e.name
        try:
            h = int(name[2:18], 16)
        except ValueError:
            continue
        st = e.stat()
        o = old.get(name)
        if o and o[0] == st.st_size and o[1] == st.st_mtime_ns:
            blob = o[2]
        else:
            blob = open(e.path, 'rb').read()
            opened += 1
        cache.append((name, st.st_size, st.st_mtime_ns, blob))
        if len(blob) >= 0x30 and blob[:4] == b'DKSH':
            entries.append((h, 1 if name[0] == 'v' else 0, blob))
    if opened or len(old) != len(cache):
        at, lines = 0, []
        for name, size, mtime, blob in cache:
            lines.append(f'{name} {size} {mtime} {at}\n')
            at += len(blob)
        with open(cache_b + '.new', 'wb') as fb:
            fb.write(b''.join(c[3] for c in cache))
        with open(cache_x + '.new', 'w') as fx:
            fx.writelines(lines)
        os.replace(cache_b + '.new', cache_b)
        os.replace(cache_x + '.new', cache_x)
    b_path, x_path = os.path.join(folder, PACK + '.bin'), os.path.join(folder, PACK + '.idx')
    at, index = 0, []
    for h, v, blob in entries:
        index.append(struct.pack('<QIIQ', h, v, len(blob), at))
        at += len(blob)
    # (40 to 55 MB a game, the same most builds: put on the card only when it changed, card_copy.py)
    import card_copy
    wrote = card_copy.write(b_path, b''.join(blob for _, _, blob in entries))
    wrote = card_copy.write(x_path, b''.join(index)) or wrote
    print(f'game shader pack: {len(entries)} shaders, {at >> 10} KB, in {folder}' + ('' if wrote else ' (already there, as it is)'))


def game_tid(game):
    import json
    return json.load(open(f'{game.rstrip("/").rstrip(chr(92))}/info.json'))['program_id'].lower()


def install(out, root, game):
    """what prepare compiled into `out`, as the game's own pack under `root` (a card, or a folder laid out as one):
    root/3ds-nx/cache/<title id>/shaders.bin"""
    write_game_pack(out, os.path.join(root, '3ds-nx', 'cache', game_tid(game)))


STUTTER_NOTE = ("Shaders: what the game's files show is compiled into the game's own pack. A draw set up in a way the files don't show (another "
                "output map, other uniform values) still has its shader compiled on the console the first time it appears: a short "
                "stutter that one time, then it is kept on the card for every start after.")


def default_out(game):
    return f'{ROOT}/build_switch/dksh_{os.path.basename(game.rstrip("/").rstrip(chr(92)))}'


def cmd_prepare(args):
    card = args.sd.rstrip('/\\') + os.sep if args.sd else None
    out = args.out or default_out(args.game)
    n, done, failed = prepare(args.game, out, args.jobs, args.max, card)
    root = card or out + '/sd'
    install(out, root, args.game)
    if not card:
        print(f'laid out as the card is in {root}: paste its 3ds-nx folder onto the card\'s root')
    print(STUTTER_NOTE)
    return 1 if failed else 0


def cmd_install(args):
    out = args.out or default_out(args.game)
    if not glob.glob(f'{out}/[vf]_*.dksh'):
        sys.exit(f'nothing compiled in {out}: run prepare first')
    install(out, args.sd.rstrip('/\\') + os.sep, args.game)
    return 0


def cmd_pack(args):
    folder = os.path.join(args.sd.rstrip('/\\') + os.sep, CARD.replace('/', os.sep))
    if not os.path.isdir(folder):
        sys.exit(f'no {folder}')
    write_pack(folder)
    return 0


def cmd_compile(args):
    done, failed = compile_folder(args.folder)
    print(f'{done} compiled, {failed} failed, in {args.folder}')
    return 1 if failed else 0


def cmd_sync(args):
    if args.sd:
        folder = os.path.join(args.sd.rstrip('/\\') + os.sep, CARD.replace('/', os.sep))
        if not os.path.isdir(folder):
            sys.exit(f'no {folder}: start a game built with --backend deko3d on that card first')
        folder = card_folder(args.sd.rstrip('/\\') + os.sep)  # (before compile_folder, which empties a folder of another compiler's)
        done, failed = compile_folder(folder)
        print(f'{done} compiled, {failed} failed, in {folder}')
        write_pack(folder)
        return 1 if failed else 0
    if not args.ftp:
        sys.exit('sync: --sd <drive> or --ftp <host[:port]>')
    host, _, port = args.ftp.partition(':')
    ftp = ftplib.FTP()
    ftp.connect(host, int(port or 5000), timeout=30)
    ftp.login()
    ftp.cwd('/' + CARD)
    names = set(ftp.nlst())
    names = {os.path.basename(n) for n in names}
    todo = sorted(n for n in names if n[:2] in ('v_', 'f_') and n.endswith('.glsl') and n[:-5] + '.dksh' not in names)
    work = tempfile.mkdtemp(prefix='dksh_')
    try:
        for n in todo:
            with open(os.path.join(work, n), 'wb') as f:
                ftp.retrbinary('RETR ' + n, f.write)
        done, failed = compile_folder(work)
        sent = 0
        for d in sorted(glob.glob(os.path.join(work, '*.dksh'))):
            with open(d, 'rb') as f:
                ftp.storbinary('STOR ' + os.path.basename(d), io.BytesIO(f.read()))
            sent += 1
        print(f'{len(todo)} new shader texts on the console; {done} compiled and {sent} sent back, {failed} failed')
    finally:
        shutil.rmtree(work, ignore_errors=True)
        ftp.quit()
    return 1 if failed else 0


# ---------------------------------------------------------------- one file of a game's shaders, to carry to another console of yours
# A game's shaders on a console are its own pack (cache/<title id>/shaders.bin, from the PC) and what the console compiled itself as it
# played (dksh/pack.bin, every game's together: the game's dkmap.txt names which are its). export gathers both into one file,
# <game>.3dsnx-shaders (a zip: shaders.bin, shaders.idx, and the game's fs_keys.bin, the states it met, for a PC's prepare); import
# adds one into another console's pack for the game, keeping what it had. Only for your own consoles: the vertex shaders are
# translations of the game's own programs.
SHARE_EXT = '.3dsnx-shaders'


def read_pack(bin_path, idx_path):
    """{(hash, vertex): bytes} of a pack (pack.bin's or a game's)"""
    import struct
    entries = {}
    if not (os.path.exists(bin_path) and os.path.exists(idx_path)):
        return entries
    data, idx = open(bin_path, 'rb').read(), open(idx_path, 'rb').read()
    for o in range(0, len(idx) - 23, 24):
        h, v, size, at = struct.unpack_from('<QIIQ', idx, o)
        blob = data[at:at + size]
        if len(blob) == size and size >= 0x30 and blob[:4] == b'DKSH':
            entries[(h, v)] = blob
    return entries


def write_pack_files(entries, bin_path, idx_path):
    import struct
    at = 0
    with open(bin_path, 'wb') as b, open(idx_path, 'wb') as x:
        for (h, v), blob in sorted(entries.items()):
            b.write(blob)
            x.write(struct.pack('<QIIQ', h, v, len(blob), at))
            at += len(blob)
    return at


def export_shaders(link, tid, out_file, log=print):
    """a console's shaders for one game (its title id) into out_file. Returns how many"""
    import zipfile
    tid = tid.lower()
    work = tempfile.mkdtemp(prefix='dksh_export_')
    try:
        def fetch(remote, local):
            try:
                link.get(remote, local)
                return True
            except Exception:  # (not on this card: a game never played there, or played only with OpenGL)
                return False
        game = f'/3ds-nx/cache/{tid}'
        have = {}
        if fetch(f'{game}/shaders.bin', f'{work}/g.bin') and fetch(f'{game}/shaders.idx', f'{work}/g.idx'):
            have.update(read_pack(f'{work}/g.bin', f'{work}/g.idx'))
        from_pack = 0
        if fetch(f'{game}/dkmap.txt', f'{work}/dkmap.txt') and fetch('/3ds-nx/dksh/pack.bin', f'{work}/p.bin') and \
                fetch('/3ds-nx/dksh/pack.idx', f'{work}/p.idx'):
            names = set()
            for line in open(f'{work}/dkmap.txt', errors='replace'):
                parts = line.split()
                if len(parts) == 3:
                    try:
                        names.add((int(parts[2], 16), 0 if parts[0][0] in 'fF' else 1))
                    except ValueError:
                        pass
            for key, blob in read_pack(f'{work}/p.bin', f'{work}/p.idx').items():
                if key in names and key not in have:
                    have[key] = blob
                    from_pack += 1
        if not have:
            raise RuntimeError(f'no shaders of {tid} on {link.name}: the game has to be prepared or played there with deko3d first')
        write_pack_files(have, f'{work}/shaders.bin', f'{work}/shaders.idx')
        with zipfile.ZipFile(out_file, 'w', zipfile.ZIP_DEFLATED) as z:
            z.writestr('info.txt', f'title_id = {tid}\nshaders = {len(have)}\n')
            z.write(f'{work}/shaders.bin', 'shaders.bin')
            z.write(f'{work}/shaders.idx', 'shaders.idx')
            if fetch(f'{game}/fs_keys.bin', f'{work}/fs_keys.bin'):
                z.write(f'{work}/fs_keys.bin', 'fs_keys.bin')
        log(f'{len(have)} shaders of {tid} ({from_pack} compiled by the console itself) into {out_file}')
        return len(have)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def share_info(in_file):
    """what a .3dsnx-shaders file holds: (title id, 16 hex lower; how many shaders). Raises ValueError for another kind of file"""
    import zipfile
    try:
        with zipfile.ZipFile(in_file) as z:
            info = dict(l.split(' = ', 1) for l in z.read('info.txt').decode().splitlines() if ' = ' in l)
            idx = z.getinfo('shaders.idx').file_size
    except (zipfile.BadZipFile, KeyError, OSError) as e:
        raise ValueError(f'not a shader pack: {e}')
    tid = info.get('title_id', '').strip().lower()
    if not re.fullmatch(r'[0-9a-f]{16}', tid):
        raise ValueError('not a shader pack: no title id in it')
    return tid, idx // 24


def console_packs(link):
    """{title id (16 hex lower): shaders in its pack} for every game with a deko3d shader pack on a console's card"""
    import gui_core
    out = {}
    work = tempfile.mkdtemp(prefix='dksh_list_')
    try:
        for name, is_dir in gui_core.list_dir(link, '/3ds-nx/cache'):
            if not is_dir or not re.fullmatch(r'[0-9a-fA-F]{16}', name):
                continue
            try:
                link.get(f'/3ds-nx/cache/{name}/shaders.idx', f'{work}/i')
                out[name.lower()] = os.path.getsize(f'{work}/i') // 24
            except Exception:  # (a folder with only OpenGL's files, or none yet)
                pass
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return out


def import_shaders(link, in_file, log=print, tid=None):
    """a file export_shaders wrote, added to the game's own pack on a console (what that pack had stays). Returns how many it has now.
    tid: the game to add them to, when not the one the file names (another region of the same game)"""
    import zipfile
    work = tempfile.mkdtemp(prefix='dksh_import_')
    try:
        with zipfile.ZipFile(in_file) as z:
            info = dict(l.split(' = ', 1) for l in z.read('info.txt').decode().splitlines() if ' = ' in l)
            tid = (tid or info['title_id']).strip().lower()
            z.extract('shaders.bin', work)
            z.extract('shaders.idx', work)
        entries = read_pack(f'{work}/shaders.bin', f'{work}/shaders.idx')
        game = f'/3ds-nx/cache/{tid}'
        try:
            link.get(f'{game}/shaders.bin', f'{work}/old.bin')
            link.get(f'{game}/shaders.idx', f'{work}/old.idx')
            old = read_pack(f'{work}/old.bin', f'{work}/old.idx')
        except Exception:
            old = {}
        added = len(set(entries) - set(old))
        old.update(entries)
        write_pack_files(old, f'{work}/new.bin', f'{work}/new.idx')
        # (the game reads its pack only at its start: import while it isn't running)
        link.put(f'{work}/new.bin', f'{game}/shaders.bin')
        link.put(f'{work}/new.idx', f'{game}/shaders.idx')
        log(f'{added} new shaders for {tid} on {link.name}: {len(old)} in its pack now')
        return len(old)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def cmd_export(args):
    import console_link
    link = console_link.open_link(args.source)
    try:
        export_shaders(link, args.tid, args.out or f'{args.tid}{SHARE_EXT}')
    finally:
        link.close()
    return 0


def cmd_import(args):
    import console_link
    link = console_link.open_link(args.dest)
    try:
        import_shaders(link, args.file)
    finally:
        link.close()
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--target', default='switch', choices=('switch', 'switch2'),
                    help='switch (uam, 3ds-nx/dksh) or switch2 (uam2, 3ds-nx/dksh2 and port/switch/dksh2)')
    sub = ap.add_subparsers(dest='cmd', required=True)
    sub.add_parser('fixed', help='the shaders every game needs, into port/switch/dksh (dksh2 with --target switch2)')
    c = sub.add_parser('compile', help='every .glsl in a folder without a .dksh')
    c.add_argument('folder')
    s = sub.add_parser('sync', help="the console's own folder: compile what it wrote, put the results back")
    s.add_argument('--sd', help='the card as a drive or folder (its 3ds-nx/dksh)')
    s.add_argument('--ftp', help='host[:port] of ftpd on the console (port 5000 by default)')
    k = sub.add_parser('pack', help="the card's compiled shaders into one file the console reads whole at start")
    k.add_argument('--sd', required=True)
    g = sub.add_parser('pregen', help="shaders for the states a game's files say it draws, before the console asks")
    g.add_argument('game', help='games/<game>')
    g.add_argument('--sd')
    g.add_argument('--ftp')
    g.add_argument('--max', type=int, default=2000, help='lit variants to make at most')
    g.add_argument('--no-send', action='store_true', help='compile and count only')
    q = sub.add_parser('prepare', help="every shader the game's files show, compiled here and put in the card's pack (build_switch.py does it)")
    q.add_argument('game', help='games/<game>')
    q.add_argument('--sd', help='the card as a drive or folder')
    q.add_argument('--out', help='where the compiled shaders are kept between builds')
    q.add_argument('--jobs', type=int, default=8)
    q.add_argument('--max', type=int, default=2000, help='lit fragment variants to make at most')
    i = sub.add_parser('install', help='what prepare compiled, onto a card as the game\'s own pack, compiling nothing')
    i.add_argument('game', help='games/<game>')
    i.add_argument('--sd', required=True, help='the card as a drive or folder')
    i.add_argument('--out', help='where prepare kept the compiled shaders')
    e = sub.add_parser('export', help="one game's shaders from a console (card, ftp://host, ttx://host) into one file, for your other consoles")
    e.add_argument('source', help='I: (the card), ftp://host[:port] or ttx://host[:port]')
    e.add_argument('tid', help="the game's title id (16 hex digits)")
    e.add_argument('--out', help=f'the file (default <title id>{SHARE_EXT})')
    m = sub.add_parser('import', help="a file export wrote, added to the game's pack on a console")
    m.add_argument('file')
    m.add_argument('dest', help='I: (the card), ftp://host[:port] or ttx://host[:port]')
    args = ap.parse_args()
    set_target(args.target)
    sys.exit({'export': cmd_export, 'import': cmd_import, 'prepare': cmd_prepare, 'fixed': cmd_fixed, 'compile': cmd_compile, 'sync': cmd_sync, 'pregen': cmd_pregen, 'pack': cmd_pack, 'install': cmd_install}[args.cmd](args) or 0)


if __name__ == '__main__':
    main()
