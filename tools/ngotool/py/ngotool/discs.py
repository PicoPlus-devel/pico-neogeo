"""ngoTool's Neo Geo CD discs (ngt_discs.h, ngt_discs.c): found in a folder of
discs as picoNeoGeo takes them, and copied to the card as they are. A disc
is a .cue sheet and the track files it names: in a folder of its own, loose
in the folder of discs, or in a zip (Redump's form), which is unpacked while
it is copied. A disc goes to <dest>/<sheet>/."""
import os
import zipfile

from . import VERSION, convert, job, plat
from .mame import _ieq, _low

FOLDER, CUE, ZIP = range(3)
FORM_NAME = ('folder', 'cue sheet', 'zip')
MAX_DISCS = 256  # the board lists this many (main.cpp MAX_DISCS)
CUE_MAX = 65536  # the board reads a sheet up to this size (ngcd_disc.c)
TRACKS = 99  # and this many tracks
_CHUNK = 1 << 20
_CHD_NOTE = "a CHD image, which picoNeoGeo does not read: chdman extractcd makes its .cue sheet and tracks"


class Disc:
    __slots__ = ('name', 'from_', 'where', 'form', 'file', 'size', 'total', 'problem')

    def __init__(self):
        self.name = self.from_ = self.where = self.problem = ''
        self.form = 0
        self.file = []  # each one's name in where (in a zip its path there), file[0] the sheet
        self.size = []
        self.total = 0


def _ends(name, ext):
    return len(name) > len(ext) and _low(name[-len(ext):]) == ext


def _base(path):
    """the part of a path after its last '/' or '\\' (in a zip too)"""
    k = max(path.rfind('/'), path.rfind('\\'))
    return path[k + 1:]


# --- A sheet: the files it names, and why the board could not play it ------

class _Cue:
    def __init__(self):
        self.file = []
        self.problem = ''

    def bad(self, text):
        if not self.problem:  # the first one found is the one told
            self.problem = text


def _skip_ws(t, p, end):
    while p < end and t[p] in ' \t':
        p += 1
    return p


def _word(t, p, end, n):
    q = p
    while q < end and t[q] not in ' \t\r':
        q += 1
    return t[p:q][:n - 1], q


def _keyword(t, p, end, kw):
    n = len(kw)
    return end - p > n and _low(t[p:p + n]) == _low(kw) and t[p + n] in ' \t'


def _parse(data, c):
    """the sheet's lines as ngcd_disc.c reads them"""
    if len(data) > CUE_MAX:
        c.bad('its .cue sheet is larger than %d KB' % (CUE_MAX >> 10))
        return
    t = data.decode('utf-8', 'surrogateescape')
    tracks = 0
    line = 0
    while line < len(t):
        end = t.find('\n', line)
        nxt = end + 1 if end >= 0 else len(t)
        if end < 0:
            end = len(t)
        p = _skip_ws(t, line, end)
        if _keyword(t, p, end, 'FILE'):
            p = _skip_ws(t, p + 4, end)
            ok = True
            if p < end and t[p] == '"':
                q = t.find('"', p + 1, end)
                if q < 0:
                    ok, name = False, ''
                else:
                    name, p = t[p + 1:q][:511], q + 1
            else:
                name, p = _word(t, p, end, 512)
            ftype = _word(t, _skip_ws(t, p, end), end, 32)[0]
            if not ok or not name:
                c.bad('its .cue sheet has a FILE line the board cannot read')
                line = nxt
                continue
            if '/' in name or '\\' in name:
                c.bad('its .cue sheet names a file in another folder (%s)' % name)
            elif _low(ftype) not in ('binary', 'wave'):
                c.bad('its tracks are %s files: the board plays BINARY and WAVE tracks' % (ftype or 'unknown'))
            if not any(_ieq(f, name) for f in c.file):
                c.file.append(name)
        elif _keyword(t, p, end, 'TRACK'):
            p = _skip_ws(t, p + 5, end)
            _no, p = _word(t, p, end, 16)
            ttype = _word(t, _skip_ws(t, p, end), end, 32)[0]
            if not c.file:
                c.bad('its .cue sheet has a TRACK before its first FILE')
            elif _low(ttype) not in ('audio', 'mode1/2048', 'mode1/2352', 'mode2/2352'):
                c.bad('it has a track of type %s, which the board does not read' % (ttype or 'unknown'))
            tracks += 1
        line = nxt
    if not tracks:
        c.bad('its .cue sheet names no tracks')
    elif tracks > TRACKS:
        c.bad('it has more than %d tracks' % TRACKS)


# --- The list ----------------------------------------------------------------

def _add(out, d):
    """d into the list; of a name there already the lower form stays"""
    for i, o in enumerate(out):
        if _ieq(o.name, d.name):
            if d.form < o.form:
                out[i] = d
            return
    out.append(d)


def _new(sheet, from_, where, form, sheet_size, c):
    d = Disc()
    b = _base(sheet)
    d.name = b[:-4]
    d.from_, d.where, d.form = from_, where, form
    d.file = [sheet]
    d.size = [sheet_size]
    d.total = sheet_size
    d.problem = c.problem
    return d


def _folder_disc(out, folder, names, sheet, form, from_):
    path = os.path.join(folder, sheet)
    st = plat.stat(path)
    if st is None or st.dir:
        return
    c = _Cue()
    if st.size > CUE_MAX:
        c.bad('its .cue sheet is larger than %d KB' % (CUE_MAX >> 10))
    else:
        try:
            with open(path, 'rb') as f:
                data = f.read()
        except OSError:
            data = None
        if data is not None and len(data) == st.size:
            _parse(data, c)
        else:
            c.bad('its .cue sheet cannot be read')
    d = _new(sheet, from_, folder, form, st.size, c)
    for name in c.file:
        have = next((n for n in names or () if _ieq(n, name)), None)
        fs = plat.stat(os.path.join(folder, have)) if have else None
        if fs is None or fs.dir:
            if not d.problem:
                d.problem = '%s, which its .cue sheet names, is missing' % name
            d.file.append(name)
            d.size.append(0)
            continue
        d.file.append(have)
        d.size.append(fs.size)
        d.total += fs.size
    _add(out, d)


def _zip_discs(out, path, log):
    zname = _base(path)
    try:
        z = zipfile.ZipFile(path)
        infos = z.infolist()
    except (OSError, zipfile.BadZipFile, ValueError, EOFError, NotImplementedError):
        if log:
            log('%s: the zip cannot be read' % zname)
        return False
    found = 0
    with z:
        for st in infos:
            if st.is_dir() or not _ends(st.filename, '.cue') or _base(st.filename).startswith('.'):
                continue
            found += 1
            c = _Cue()
            if st.file_size > CUE_MAX:
                c.bad('its .cue sheet is larger than %d KB' % (CUE_MAX >> 10))
            else:
                try:
                    _parse(z.read(st), c)
                except Exception:  # anything the zip's data gives: a broken zip
                    c.bad('its .cue sheet cannot be unpacked (the zip is broken)')
            d = _new(st.filename, zname, path, ZIP, st.file_size, c)
            prefix = st.filename[:len(st.filename) - len(_base(st.filename))]
            for name in c.file:
                ts = next((i for i in infos if not i.is_dir() and len(i.filename) == len(prefix) + len(name) and
                           i.filename.startswith(prefix) and _ieq(i.filename[len(prefix):], name)), None)
                if ts is None:
                    if not d.problem:
                        d.problem = '%s, which its .cue sheet names, is missing' % name
                    d.file.append(name)
                    d.size.append(0)
                    continue
                d.file.append(ts.filename)
                d.size.append(ts.file_size)
                d.total += ts.file_size
            _add(out, d)
    if not found and log:
        log('%s: no .cue sheet in the zip' % zname)
    return True


# --- Finding the discs ---------------------------------------------------------

def _sub_folder(out, folder, name, log):
    names = plat.listdir(folder)
    if names is None:
        return
    sheets = chd = tracks = 0
    for n in names:
        if n.startswith('.'):
            continue
        if _ends(n, '.cue'):
            _folder_disc(out, folder, names, n, FOLDER, name)
            sheets += 1
        chd += _ends(n, '.chd')
        tracks += _ends(n, '.bin') or _ends(n, '.iso') or _ends(n, '.img')
    if log and not sheets and chd:
        log('%s: %s' % (name, _CHD_NOTE))
    elif log and not sheets and tracks:
        log('%s: no .cue sheet in it' % name)


def _sort_key(d):
    return _low(d.name).encode('utf-8', 'surrogateescape'), d.name.encode('utf-8', 'surrogateescape')


def scan(src, out, log=None):
    """src's discs added to out (a list of Disc, kept sorted by name): src a
    disc (a .cue sheet, a zip) or a folder of them. False: src cannot be read."""
    st = plat.stat(src)
    if st is None:
        return False
    if not st.dir:
        name = _base(src)
        if _ends(name, '.cue'):
            folder = os.path.dirname(src) or '.'
            _folder_disc(out, folder, plat.listdir(folder), name, CUE, name)
        elif _ends(name, '.zip'):
            _zip_discs(out, src, log)
        elif log and _ends(name, '.chd'):
            log('%s: %s' % (name, _CHD_NOTE))
        elif log:
            log('%s: not a disc (a .cue sheet, a zip, or a folder of discs)' % name)
    else:
        names = plat.listdir(src)
        if names is None:
            return False
        for name in names:
            if name.startswith('.'):
                continue
            path = os.path.join(src, name)
            es = plat.stat(path)
            if es is None:
                continue
            if es.dir:
                _sub_folder(out, path, name, log)
            elif _ends(name, '.cue'):
                _folder_disc(out, src, names, name, CUE, name)
            elif _ends(name, '.zip'):
                _zip_discs(out, path, log)
            elif log and _ends(name, '.chd'):
                log('%s: %s' % (name, _CHD_NOTE))
    out.sort(key=_sort_key)
    return True


# --- Their copies --------------------------------------------------------------

def dest(card=None, folder=None):
    """where the discs go: the card's /roms/neogeocd (card the root), or folder"""
    return os.path.join(card, 'roms', 'neogeocd') if card is not None else folder


def state(dest_dir, d):
    """job.MISSING, job.OLD, job.CURRENT or job.LEFT_OUT (d has a problem)"""
    if d.problem:
        return job.LEFT_OUT
    folder = os.path.join(dest_dir, d.name)
    st = plat.stat(folder)
    if st is None or not st.dir:
        return job.MISSING
    for name, size in zip(d.file, d.size):
        fs = plat.stat(os.path.join(folder, _base(name)))
        if fs is None or fs.dir or fs.size != size:
            return job.OLD
    return job.CURRENT


class _Stop(Exception):
    pass


def _copy_file(d, i, z, out, done, progress):
    """one of d's files to out: (1 copied | 0 failed | -1 stopped, why, bytes done)"""
    name = _base(d.file[i])
    try:
        f = open(out, 'wb')
    except OSError:
        return 0, '%s cannot be written' % name, done
    written = 0
    result, why = 1, ''
    try:
        with f:
            try:
                src = z.open(d.file[i]) if z is not None else open(os.path.join(d.where, d.file[i]), 'rb')
            except Exception:
                src = None
            if src is None:
                result, why = 0, '%s cannot be %s' % (name, 'unpacked (the zip is broken)' if z is not None else 'read')
            else:
                with src:
                    while True:
                        try:
                            buf = src.read(_CHUNK)
                        except Exception:
                            result, why = 0, '%s cannot be %s' % (
                                name, 'unpacked (the zip is broken)' if z is not None else 'read')
                            break
                        if not buf:
                            break
                        f.write(buf)
                        written += len(buf)
                        if progress is not None and progress(done + written, d.total):
                            raise _Stop()
    except _Stop:
        result = -1
    except OSError:
        result, why = 0, '%s cannot be written' % name
    if result == 1:
        fs = plat.stat(out)
        if fs is None or fs.size != d.size[i]:
            result, why = 0, '%s cannot be written' % name
    if result != 1:
        try:
            os.remove(out)
        except OSError:
            pass
    return result, why, done + d.size[i]


def room(dest_dir, d, disk):
    """ngt_disc_room(): what d's copy in dest_dir takes of the disk"""
    folder = os.path.join(dest_dir, d.name)
    need = 0 if plat.stat(folder) is not None else disk.cluster
    for name, size in zip(d.file, d.size):
        need += disk.on_disk(size)
        st = plat.stat(os.path.join(folder, _base(name)))
        if st is not None and not st.dir:
            need -= disk.on_disk(st.size)
    return need


def copy(dest_dir, d, progress=None, log=None):
    """d into dest_dir/<name>/: its tracks first, its sheet last. progress(done,
    total) returns True to stop. 1: copied, 0: failed, -1: stopped."""
    say = log or (lambda line: None)
    if d.problem:
        say('%s: left out: %s' % (d.name, d.problem))
        return 0
    folder = os.path.join(dest_dir, d.name)
    if not plat.mkdirs(folder):
        say('%s: failed: %s cannot be made' % (d.name, folder))
        return 0
    disk = plat.Disk(folder)  # room for it, with the space of what it replaces
    need = room(dest_dir, d, disk)
    if disk.free is not None and disk.free < need:
        say('%s: failed: it needs %.1f MB, the disk has %.1f MB free' % (d.name, need / 1048576.0,
                                                                           disk.free / 1048576.0))
        try:
            os.rmdir(folder)  # when nothing is in it
        except OSError:
            pass
        return 0
    try:  # the sheet away first: the board lists the folder only once it is back
        os.remove(os.path.join(folder, _base(d.file[0])))
    except OSError:
        pass
    z = None
    if d.form == ZIP:
        try:
            z = zipfile.ZipFile(d.where)
        except (OSError, zipfile.BadZipFile, ValueError, EOFError, NotImplementedError):
            say('%s: failed: %s cannot be read' % (d.name, d.from_))
            return 0
    t0 = plat.now()
    r, why, done = 1, '', 0
    try:
        order = list(range(1, len(d.file))) + [0]  # the tracks, then the sheet
        for i in order:
            r, why, done = _copy_file(d, i, z, os.path.join(folder, _base(d.file[i])), done, progress)
            if r != 1:
                break
    finally:
        if z is not None:
            z.close()
    if r != 1:
        try:
            os.rmdir(folder)  # when nothing is left in it
        except OSError:
            pass
    if r < 0:
        say('%s: stopped: its copy is not whole, and the board leaves it out' % d.name)
    elif r == 0:
        say('%s: failed: %s' % (d.name, why))
    else:
        say('%s: copied from %s, %d files, %.1f MB, %.1f s' % (d.name, d.from_, len(d.file), d.total / 1048576.0,
                                                               plat.now() - t0))
    return r


def count_note(dest_dir):
    """a line when the board has no room in its list for all discs of dest_dir,
    after the games of the neogeo folder beside it, else ''"""
    names = plat.listdir(dest_dir)
    if names is None:
        return ''
    discs = 0
    for n in names:
        if n.startswith('.'):
            continue
        path = os.path.join(dest_dir, n)
        st = plat.stat(path)
        if st is None:
            continue
        if not st.dir:
            discs += _ends(n, '.cue')
            continue
        sub = plat.listdir(path) or []
        discs += any(not s.startswith('.') and _ends(s, '.cue') for s in sub)
    if not discs:
        return ''
    # the cartridge games come first, the discs get what is left of the list
    games = len(convert.scan(os.path.join(dest_dir, '..', 'neogeo')) or [])
    room = min(max(convert.MAX_GAMES - games, 0), MAX_DISCS)
    if discs > room:
        return 'the card holds %d games and %d discs: the board lists %d of the discs' % (games, discs, room)
    return ''


def banner(dest_dir):
    return 'ngoTool %s: Neo Geo CD discs, copied as they are, into %s' % (VERSION, dest_dir)
