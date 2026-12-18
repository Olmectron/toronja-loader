"""A lock between builds running at the same time (the window's queue can run several): what they share, the runtime's objects in
the work folder and the helper programs dk_shaders.py keeps, is made by one of them at a time; the game's own code, the biggest part,
still compiles side by side. Held by an open file: the system lets it go if the build dies."""
import contextlib
import os
import time


@contextlib.contextmanager
def held(path, say=None):
    os.makedirs(os.path.dirname(path) or '.', exist_ok=True)
    f = open(path, 'a+b')
    told = False
    try:
        while True:
            try:
                if os.name == 'nt':
                    import msvcrt
                    f.seek(0)
                    msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(f.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if say and not told:
                    print(say, flush=True)
                    told = True
                time.sleep(0.5)
        yield
    finally:
        try:
            if os.name == 'nt':
                import msvcrt
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
        except OSError:
            pass
        f.close()
