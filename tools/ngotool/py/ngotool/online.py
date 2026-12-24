"""Online pictures (ngt_online.c's, in Python): a game's title screen, a
picture of it being played and its box art from libretro-thumbnails
(github.com/libretro-thumbnails, "SNK - Neo Geo" and "SNK - Neo Geo CD"),
free and without an account, at the commits online_names.py was made from
(tools/mkonline.py)."""
import os

from . import png
from .online_names import CD_COMMIT, CD_REPO, COMMIT, DISC_ALSO, DISCS, NAMES, REPO

TITLE, INGAME, BOXART = range(3)
KINDS = 3
KIND_KEYS = ('title', 'ingame', 'boxart')  # on the command line and in online.txt
KIND_WORDS = ('title screen', 'in-game picture', 'box art')  # in the log
KIND_PLURAL = ('title screens', 'in-game pictures', 'box art')
FOLDERS = ('Named_Titles', 'Named_Snaps', 'Named_Boxarts')
PIC_W, PIC_H = 128, 96
PIC_FILE = 4 + 2 * PIC_W * PIC_H
MAX_PNG = 16 << 20  # bytes a picture, at most
TIMEOUT = 30  # seconds
_ORDER = ('world', 'usa', 'export', 'europe', 'japan')
_UNSAFE = '&*/:`<>?\\|"'


def name(set_, kind):
    """the name of set's kind picture there (a clone without its own of that
    kind: its parent's); None: none"""
    n = NAMES.get(set_)
    return n[kind] if n and 0 <= kind < KINDS else None


def _lower(s):
    return ''.join(chr(ord(c) + 32) if 'A' <= c <= 'Z' else c for c in s)


def _title_len(s):
    i = s.find(' (')
    return i if i >= 0 else len(s)


def _region(s):
    i = s.find(' (')
    if i < 0:
        return ''
    j = s.find(')', i + 2)
    return _lower(s[i + 2:] if j < 0 else s[i + 2:j])


def disc(name_, kind):
    """The Neo Geo CD: the name libretro-thumbnails gives kind's picture of the
    disc named name_ (its .cue sheet's name, each of &*\\/:`<>?|" taken as
    _): that name (else that name, case ignored), else one of the same title
    (to its first " ("), case ignored, whose region (its first brackets) is
    the disc's, else the first of World, USA, Export, Europe and Japan it
    holds; of equals the first; else the name online_names.py's DISC_ALSO
    gives the disc. None: none."""
    if not name_ or not 0 <= kind < KINDS:
        return None
    f = ''.join('_' if c in _UNSAFE else c for c in name_)
    bit = 1 << kind
    have = [n for n, k in DISCS if k & bit]
    for n in have:
        if n == f:
            return n
    lf = _lower(f)
    for n in have:
        if _lower(n) == lf:
            return n
    tl = _title_len(f)
    want = _region(f)
    best, best_score = None, 99
    for n in have:
        if _title_len(n) != tl or _lower(n[:tl]) != lf[:tl]:
            continue
        has = _region(n)
        score = 6
        if want and want == has:
            score = 0
        else:
            for k, w in enumerate(_ORDER):
                if w in has:
                    score = 1 + k
                    break
        if score < best_score:
            best, best_score = n, score
    if best is None:
        for d, n in DISC_ALSO:
            if _lower(d) == lf and n in have:
                return n
    return best


def _where(env, repo, name_, kind):
    """where kind's picture named name_ is: raw.githubusercontent.com at the
    commit the table was made from, the name percent-encoded; or the folder
    the environment's env names"""
    base = os.environ.get(env) or 'https://raw.githubusercontent.com/libretro-thumbnails/%s' % repo
    if not (base.startswith('https://') or base.startswith('http://')):
        return '%s/%s/%s.png' % (base, FOLDERS[kind], name_)
    safe = set(b'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~')
    return '%s/%s/%s.png' % (base, FOLDERS[kind],
                             ''.join(chr(c) if c in safe else '%%%02X' % c for c in name_.encode('utf-8')))


class Error(Exception):
    pass


def _get(env, repo, name_, kind, fetch):
    """name_'s kind picture as the carousel's (PIC_W x PIC_H RGB555 values);
    None: not there. Error: not fetched."""
    if name_ is None or not 0 <= kind < KINDS:
        return None
    url = _where(env, repo, name_, kind)
    try:
        data = fetch(url, MAX_PNG, TIMEOUT)
    except Exception as e:  # pictures._Error(text, status)
        status = e.args[1] if len(e.args) > 1 else 0
        if status == 404:
            return None
        if not (url.startswith('https://') or url.startswith('http://')) and not os.path.isfile(url):
            return None
        raise Error(e.args[0] if e.args else 'no answer')
    try:
        w, h, rgb = png.decode(data)
    except png.Error as e:
        raise Error('not a picture ngoTool reads: %s' % e)
    if kind == BOXART:
        return png.fit(rgb, w, h, PIC_W, PIC_H)
    return png.screen(rgb, w, h, PIC_W, PIC_H)


def get(set_, kind, fetch):
    """set's kind picture (name()); the environment's NGT_LIBRETRO names
    another place to fetch from, for tests"""
    return _get('NGT_LIBRETRO', REPO + '/' + COMMIT, name(set_, kind), kind, fetch)


def get_disc(name_, kind, fetch):
    """the disc's kind picture (disc()); NGT_LIBRETRO_CD as NGT_LIBRETRO"""
    return _get('NGT_LIBRETRO_CD', CD_REPO + '/' + CD_COMMIT, disc(name_, kind), kind, fetch)


def pic_file(pic):
    """the carousel's picture as a .555 file's bytes: width, height, then the
    pixels, all little endian"""
    out = bytearray(PIC_FILE)
    out[0], out[1], out[2], out[3] = PIC_W & 255, PIC_W >> 8, PIC_H & 255, PIC_H >> 8
    for i, v in enumerate(pic):
        out[4 + 2 * i] = v & 255
        out[5 + 2 * i] = v >> 8
    return bytes(out)
