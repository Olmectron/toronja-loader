"""Plays the PC's program by itself, off the screen and without the keyboard's focus, for tests:

    python tools/pc/drive.py <toronja-loader.exe> <data folder> "wait 4; key down 3; key a; wait 20; shot game.png; hold up 2; key esc; size 1920 1080; click 900 500; drag 100 100 400 300; type Link"

Keys are the controller's buttons as in the program's own list (a, b, start, d-pad up/down/left/right, stick_up...), or esc; in the lists and menus A, B, X, Y, plus, minus,
Up, Down, Left, Right, enter and esc. Pictures are the
window's. What the program prints goes to <data folder>/out.txt (a --console build). At the end it is closed, and what it used is printed."""
import ctypes, ctypes.wintypes as W, os, subprocess, sys, time

u, g, k = ctypes.windll.user32, ctypes.windll.gdi32, ctypes.windll.kernel32
KEYS = dict(a='A', b='S', x='Z', y='X', l='Q', r='W', zl='1', zr='2', up='T', down='G', left='F', right='H', c_up='I', c_down='K', c_left='J', c_right='L', upright='U')
KEYS = {n: ord(v) for n, v in KEYS.items()} | {f'num{i}': 0x60 + i for i in range(10)} | {f'f{i}': 0x6F + i for i in range(1, 11)} | dict(start=0x0D, select=0x08, stick_up=0x26, stick_down=0x28, stick_left=0x25, stick_right=0x27, esc=0x1B, r3=9,
    # (the lists' and menus' own)
    enter=0x0D, next=0x22, I=0x49, K=0x4B, A=0x41, B=0x42, V=0x56, X=0x58, Y=0x59, plus=0x6B, minus=0x6D, Up=0x26, Down=0x28, Left=0x25, Right=0x27)
u.PostMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, W.LPARAM]
u.SendMessageW.argtypes = [W.HWND, W.UINT, W.WPARAM, ctypes.c_wchar_p]
u.FindWindowExW.restype = W.HWND
u.FindWindowExW.argtypes = [W.HWND, W.HWND, W.LPCWSTR, W.LPCWSTR]
for f in (g.CreateCompatibleDC, g.CreateCompatibleBitmap, g.SelectObject, u.GetDC): f.restype = ctypes.c_void_p
g.CreateCompatibleDC.argtypes = g.DeleteDC.argtypes = g.DeleteObject.argtypes = [ctypes.c_void_p]
g.CreateCompatibleBitmap.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
g.SelectObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
g.GetDIBits.argtypes = [ctypes.c_void_p, ctypes.c_void_p, W.UINT, W.UINT, ctypes.c_void_p, ctypes.c_void_p, W.UINT]
u.PrintWindow.argtypes, u.ReleaseDC.argtypes = [W.HWND, ctypes.c_void_p, W.UINT], [W.HWND, ctypes.c_void_p]


ME = 1 + os.getpid() // 4 % 1000  # (its window's place, off the screen: each of these finds its own)


def window():
    """the newest window of the program (it starts itself again to change game)"""
    found = []

    @ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def each(h, _):
        c = ctypes.create_unicode_buffer(64)
        u.GetClassNameW(h, c, 64)
        x = W.RECT()
        u.GetWindowRect(h, ctypes.byref(x))
        if c.value == 'ToronjaLoader' and x.left == -20000 - 10 * ME: found.append(h)
        return True
    u.EnumWindows(each, 0)
    return found[0] if found else None


def box():
    """the dialog its window has open"""
    found, mine, its = [], W.DWORD(), W.DWORD()
    u.GetWindowThreadProcessId(window(), ctypes.byref(mine))

    @ctypes.WINFUNCTYPE(W.BOOL, W.HWND, W.LPARAM)
    def each(h, _):
        c = ctypes.create_unicode_buffer(64)
        u.GetClassNameW(h, c, 64), u.GetWindowThreadProcessId(h, ctypes.byref(its))
        if c.value == '#32770' and its.value == mine.value: found.append(h)
        return True
    u.EnumWindows(each, 0)
    return found[0] if found else None


def shot(path, h=None, tries=6):
    from PIL import Image
    h = h or window()
    if not h: return print('no window for', path)
    r = W.RECT()
    u.GetClientRect(h, ctypes.byref(r))
    w, t = r.right, r.bottom
    screen = u.GetDC(None)
    dc, bm = g.CreateCompatibleDC(screen), g.CreateCompatibleBitmap(screen, w, t)
    g.SelectObject(dc, bm)
    u.PrintWindow(h, dc, 3)  # (the inside, whoever draws it)
    head = (ctypes.c_uint32 * 10)(40, w, (-t) & 0xFFFFFFFF, 1 | 32 << 16)
    buf = ctypes.create_string_buffer(w * t * 4)
    g.GetDIBits(dc, bm, 0, t, buf, head, 0)
    im = Image.frombuffer('RGB', (w, t), buf, 'raw', 'BGRX', 0, 1)
    im.save(path)
    g.DeleteDC(dc), g.DeleteObject(bm), u.ReleaseDC(None, screen)
    if tries > 1 and not im.getbbox(): time.sleep(.13), shot(path, h, tries - 1)  # (taken between two pictures: black)


def press(name, seconds):
    if h := window():
        u.PostMessageW(h, 0x100, KEYS[name], 1)
        time.sleep(seconds)
        u.PostMessageW(h, 0x101, KEYS[name], 0xC0000001)


def main():
    u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    exe, data, steps = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2]), sys.argv[3]
    out = open(data + '/out.txt', 'wb')
    p = subprocess.Popen([exe] + sys.argv[4:], env=os.environ | {'TORONJA_HIDDEN': str(ME), 'TORONJA_DATA': data}, stdout=out, stderr=out, creationflags=0x08000000)
    t0 = time.time()
    try:
        for s in filter(None, (x.strip() for x in steps.split(';'))):
            c, *a = s.split()
            if c == 'wait': time.sleep(float(a[0]))
            elif c == 'until':  # a line in what it prints, within some seconds
                end = time.time() + float(a[0])
                while time.time() < end and ' '.join(a[1:]).encode() not in open(data + '/out.txt', 'rb').read(): time.sleep(.2)
            elif c == 'key':
                for _ in range(int(a[1]) if len(a) > 1 else 1): press(a[0], .08), time.sleep(.17)
            elif c == 'hold': press(a[0], float(a[1]))
            elif c == 'shot': shot(a[0])
            elif c == 'type':  # into the box a game's keyboard is
                for _ in range(100):
                    h = box()
                    edit = u.FindWindowExW(h, None, 'Edit', None) if h else None
                    if edit: break
                    time.sleep(.1)
                if not edit: print('no box to type in'); continue
                if len(a) > 1: shot(a[1], h)
                u.SendMessageW(edit, 0x0C, 0, ctypes.c_wchar_p(a[0])), u.PostMessageW(h, 0x111, 1, 0)
            elif c == 'size':  # the window's inside, in pixels
                o, i = W.RECT(), W.RECT()
                h = window()
                u.GetWindowRect(h, ctypes.byref(o)), u.GetClientRect(h, ctypes.byref(i))
                u.SetWindowPos(h, None, 0, 0, int(a[0]) + o.right - o.left - i.right, int(a[1]) + o.bottom - o.top - i.bottom, 0x16)  # (not moved or activated)
            elif c == 'drag':  # from a place of the inside to another, held
                x0, y0, x1, y1 = (int(v) for v in a[:4])
                h = window()
                at = lambda x, y: (y & 0xffff) << 16 | x & 0xffff
                u.PostMessageW(h, 0x200, 0, at(x0, y0)), u.PostMessageW(h, 0x201, 1, at(x0, y0)), time.sleep(0.1)
                for i in range(1, 21):
                    u.PostMessageW(h, 0x200, 1, at(x0 + (x1 - x0) * i // 20, y0 + (y1 - y0) * i // 20)), time.sleep(0.02)
                u.PostMessageW(h, 0x202, 0, at(x1, y1)), time.sleep(0.1)
            elif c == 'click':  # a place of the inside, in pixels
                h, at = window(), int(a[0]) | int(a[1]) << 16
                u.PostMessageW(h, 0x201, 1, at), time.sleep(.12), u.PostMessageW(h, 0x202, 0, at)
            else: raise SystemExit('unknown step: ' + s)
            for _ in range(50):  # (closing a game starts the program again: another window)
                if window() or time.time() - t0 < 5: break
                time.sleep(.1)
            else:
                print('its window is gone at:', s)
                break
    finally:
        if h := window():
            pid = W.DWORD()
            u.GetWindowThreadProcessId(h, ctypes.byref(pid))
            u.PostMessageW(h, 0x10, 0, 0)
            for _ in range(50):
                if not window(): break
                time.sleep(.1)
            else: subprocess.run(['taskkill', '/F', '/PID', str(pid.value)], capture_output=True), print('it did not close by itself')
        print(f'{time.time() - t0:.0f} s, ended with {p.poll()}')


if __name__ == '__main__':
    main()
