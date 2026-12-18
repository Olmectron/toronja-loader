"""Files put on the SD card (or on a folder laid out as one) only when what they hold changed.

A build wrote its NROs and the game's shader pack onto the card every time: 27 to 98 seconds a game (the largest one's two NROs are
200 MB each) for files that were, most builds, the ones already there. Reading the card back to compare would cost as much as
writing it, so this PC keeps a note of what it put where: the file's hash, and the size and date the card then showed for it. A
file is left alone when the card still shows that size and date (to within two seconds: cards round dates) and the hash is the
one to be written. Anything else (another card
in the drive, a file changed or deleted there by other means, the note lost with the temporary folder it is in) is written again.

    copy(src, dst)     as shutil.copy2; returns True if it wrote
    write(dst, data)   the same for bytes in memory
"""
import hashlib
import json
import os
import shutil
import tempfile

NOTES = os.path.join(os.environ.get('THREEDS_NX_TOOLS') or os.path.join(tempfile.gettempdir(), '3ds-nx-tools'), 'card_files.json')
_notes = None


def _load():
    global _notes
    if _notes is None:
        try:
            with open(NOTES, encoding='utf-8') as f:
                _notes = json.load(f)
        except (OSError, ValueError):
            _notes = {}
    return _notes


_mine = {}  # the notes this build made: what it writes over the file's (another build at once writes its own, build_lock.py)


def _save():
    import build_lock
    os.makedirs(os.path.dirname(NOTES), exist_ok=True)
    with build_lock.held(NOTES + '.lock'):
        try:
            with open(NOTES, encoding='utf-8') as f:
                disk = json.load(f)
        except (OSError, ValueError):
            disk = {}
        disk.update(_mine)
        _notes.update(disk)
        tmp = '%s.%d.new' % (NOTES, os.getpid())
        with open(tmp, 'w', encoding='utf-8') as f:
            json.dump(disk, f)
        os.replace(tmp, NOTES)


def _key(dst):
    """the place, and which volume it is on (a drive letter is whatever card is in it)"""
    dst = os.path.abspath(dst)
    try:
        volume = os.stat(os.path.dirname(dst)).st_dev
    except OSError:
        volume = 0
    return '%s|%d' % (dst.replace('\\', '/').lower(), volume)


def _there(dst, digest):
    """whether dst is known to hold the bytes with this hash"""
    try:
        st = os.stat(dst)
    except OSError:
        return False
    was = _load().get(_key(dst))
    # (the date to within a card's own rounding: FAT keeps even seconds, and Windows may show the exact one until the card is taken out)
    return bool(was) and was[0] == st.st_size and abs(was[1] - st.st_mtime_ns) <= 2_000_000_000 and was[2] == digest


def _note(dst, digest):
    """dst's date becomes an even second, which every file system keeps as it is, and the note is of what the card then shows"""
    t = os.stat(dst).st_mtime_ns // 2_000_000_000 * 2_000_000_000
    os.utime(dst, ns=(t, t))
    st = os.stat(dst)
    _load()[_key(dst)] = _mine[_key(dst)] = [st.st_size, st.st_mtime_ns, digest]
    _save()


def copy(src, dst):
    h = hashlib.sha1()
    with open(src, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    digest = h.hexdigest()
    if _there(dst, digest):
        return False
    room(dst, os.path.getsize(src))

    def shown():
        try:
            st = os.stat(dst)
            return st.st_size, st.st_mtime_ns
        except OSError:
            return None
    before = shown()
    try:
        shutil.copy2(src, dst)
    except OSError:
        # half a file there is worse than none: a game started from a cut NRO or RomFS stops, with nothing to say why. Only if the
        # copy got as far as changing it (one that could not even open the file leaves what was there)
        if shown() != before:
            try:
                os.remove(dst)
            except OSError:
                pass
        raise
    _note(dst, digest)
    return True


def room(dst, size):
    """Stops before anything is written when dst's volume hasn't the room: a card that filled halfway through a copy was left with a
    cut file (one had 460 MB free with a 200 MB NRO to write, 2026-12-08). What dst holds now is counted: it is written over."""
    try:
        free = shutil.disk_usage(os.path.dirname(os.path.abspath(dst))).free
    except OSError:
        return
    try:
        free += os.path.getsize(dst)
    except OSError:
        pass
    if size + (1 << 20) > free:
        raise OSError(28, f'not enough room for {dst}: {size >> 20} MB to write, {free >> 20} MB free there (counting the file it replaces). '
                          'Free some space on the card and build again; nothing of this file was written')


def write(dst, data):
    """Written beside and renamed over the old one: a card pulled out halfway keeps the file it had."""
    digest = hashlib.sha1(data).hexdigest()
    if _there(dst, digest):
        return False
    with open(dst + '.new', 'wb') as f:
        f.write(data)
    os.replace(dst + '.new', dst)
    _note(dst, digest)
    return True
