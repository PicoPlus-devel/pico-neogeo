"""ngoTool's converter (ngt_convert.h, ngt_convert.c): the games in a folder
of ROMs, found as the board finds them on its card (main.cpp's scan), and
each made into its optimized copy. The copy's data is the board's, byte for
byte.
"""
import os
import re

from . import mame, ngo, plat, tables
from .mame import MameError, _ieq, _low

DARKSOFT, MAMEDIR, NEO, ZIP = range(4)  # enum ngt_form: of a set found twice the lower one is taken
FORM_NAME = ('Darksoft folder', 'MAME folder', '.neo file', 'MAME zip')
MAX_GAMES = 512  # the board lists this many, discs included (nglist.h NGL_MAX_GAMES)

# ng_protection() of the machines whose Darksoft folders keep the program's rest in prom1
_SMA_PVC = {'kof99', 'garou', 'garouh', 'mslug3', 'mslug3a', 'kof2000', 'mslug5', 'svc', 'kof2003', 'kof2003h'}

STOPPED = 'stopped'


class Game:
    """ngt_game_t"""

    def __init__(self):
        self.set = ''        # the copy's name: MAME's when the table knows the set, else the source's
        self.name = ''       # the entry in its folder
        self.path = ''
        self.id = -1         # tables.GAMES, -1: a set the table does not know
        self.form = DARKSOFT
        self.copy_only = False
        self.title = self.year = self.maker = ''
        self.size = [0] * ngo.REGIONS
        self.stamp = [0] * ngo.REGIONS
        self.vb_split = 0    # Darksoft: V-B from here in vroma0
        self.p1_ofs = 0      # Darksoft: the program from here in prom1
        self.neo_ofs = [0] * ngo.REGIONS
        self.patch_kind = 0  # .neo: its program patched
        self.where = []      # MAME: its zip or folder, its parent's, more given

    def copy(self):
        g = Game()
        g.__dict__.update(self.__dict__)
        g.size, g.stamp, g.neo_ofs, g.where = list(self.size), list(self.stamp), list(self.neo_ofs), list(self.where)
        return g


# --- Names ---------------------------------------------------------------------------

def has_word(name, word):
    """main.cpp hasWord(): word anywhere in name, case ignored"""
    return _low(word) in _low(name)


_SET_LIKE = re.compile(r'[A-Za-z0-9_]{1,15}\Z')


def set_like_name(s):
    """a name as MAME names its sets: letters, digits and _, 15 at most"""
    return bool(_SET_LIKE.match(s))


def find_set(name):
    """the table's game of a set or of Darksoft's name for its folder, -1: none"""
    low = _low(name)
    for i, g in enumerate(tables.GAMES):
        if _low(g[0]) == low and len(g[0]) == len(name):
            return i
    for folder, game in tables.ALIASES:
        if _ieq(folder, name):
            return game
    return -1


def sizes_ok(size):
    """main.cpp sizesOk(): the sizes as the machine takes them"""
    return (size[ngo.P] >= 0x10000 and not size[ngo.P] & 0xffff and size[ngo.M1] >= 0x10000 and
            not size[ngo.M1] & (size[ngo.M1] - 1) and size[ngo.C] >= 0x80 and size[ngo.S] and size[ngo.VA])


def _cut(s, n):
    """s as a C char[n] keeps it: n - 1 bytes at most (a cut character left out)"""
    b = ngo.name_bytes(s)
    return s if len(b) < n else b[:n - 1].decode('utf-8', 'ignore')


def _names(g, title, year, maker):
    g.title, g.year, g.maker = _cut(title, 64), _cut(year, 8), _cut(maker, 48)


def _table_names(g):
    """MAME's title to its other names (" / "), year and maker"""
    if g.id < 0:
        _names(g, g.set or g.name, '', '')
        return
    e = tables.GAMES[g.id]
    _names(g, e[1].split(' / ', 1)[0], str(e[3]) if e[3] else '', e[2])


def _name_set(g, source_name):
    """the copy's name: MAME's for a set the table knows, else the source's;
    '' when that does not fit the copy's header (15 letters)"""
    n = tables.GAMES[g.id][0] if g.id >= 0 else source_name
    g.set = n if len(ngo.name_bytes(n)) < 16 else ''


def _read_text(path, limit):
    st = plat.stat(path)
    if st is None or st.dir or st.size > limit:
        return None
    try:
        with open(path, 'rb') as f:
            return f.read().split(b'\0', 1)[0].decode('utf-8', 'surrogateescape')
    except OSError:
        return None


class _Err(Exception):
    pass


# --- A folder's files ----------------------------------------------------------------

class _FolderFiles:
    """main.cpp FolderFiles: one pass over a folder"""

    def __init__(self):
        self.size = [0] * ngo.REGIONS
        self.stamp = [0] * ngo.REGIONS
        self.file = [''] * ngo.REGIONS
        self.p1_size = self.p1_stamp = 0
        self.p1_file = ''
        self.romset_file = ''
        self.ngo = False
        self.others = 0  # the files that are not the copy nor romset.xml


def _list_folder(d, folder):
    names = plat.listdir(d)
    if names is None:
        return None
    ff = _FolderFiles()
    copy = folder + '.NGO'
    for n in names:
        st = plat.stat(os.path.join(d, n))
        if st is None or st.dir:
            continue
        if _ieq(n, copy):
            ff.ngo = True
            continue
        if _ieq(n, 'romset.xml'):
            ff.romset_file = n
            continue  # its names, not one of its files
        ff.others += 1
        if st.size > 0xffffffff:
            continue
        for r in range(ngo.REGIONS):
            if _ieq(n, ngo.SOURCE[r]):
                ff.size[r], ff.stamp[r], ff.file[r] = st.size, st.stamp, n
        if _ieq(n, ngo.PROM1):
            ff.p1_size, ff.p1_stamp, ff.p1_file = st.size, st.stamp, n
    return ff


def _find_in(d, name):
    """a file of folder d by its name, case ignored: its path, else None"""
    for n in plat.listdir(d) or ():
        if _ieq(n, name):
            return os.path.join(d, n)
    return None


# --- Darksoft's folders --------------------------------------------------------------

def _darksoft_split(g, ff):
    """main.cpp darksoftSplit(): V-B in vroma0 by the table, the folder's own
    romset.xml or MiSTer's romsets.xml beside the folder"""
    own = lst = None
    if ff.romset_file:
        x = _read_text(os.path.join(g.path, ff.romset_file), 64 * 1024)
        own = ngo.romset(x) if x is not None else None
    if g.id < 0 and not own:
        p = _find_in(os.path.dirname(g.path) or '.', 'romsets.xml')
        if p:
            x = _read_text(p, 4 << 20)
            lst = ngo.romset(x, g.name) if x is not None else None
    kb = tables.GAMES[g.id][9] if g.id >= 0 else 0
    g.vb_split = ngo.vb_split(g.size, kb, own, lst)
    if g.vb_split:
        g.stamp[ngo.VB] = g.stamp[ngo.VA]
    rs = own or lst
    if g.id < 0 and rs and rs['title']:
        _names(g, rs['title'], rs['year'], rs['maker'])


def _probe_darksoft(g, ff):
    """main.cpp probeGame(): Darksoft's files all there, the sizes as the
    machine takes them"""
    ok = True
    for r in range(ngo.REGIONS):
        g.size[r] = ff.size[r]
        g.stamp[r] = ff.stamp[r] if ff.size[r] else 0
        if not ff.size[r] and r != ngo.VB:
            ok = False
    machine = tables.MACHINES[tables.GAMES[g.id][5]] if g.id >= 0 else ''
    if ok and machine in _SMA_PVC and ff.p1_size:
        g.p1_ofs = g.size[ngo.P]
        g.size[ngo.P] += ff.p1_size
        g.stamp[ngo.P] ^= ff.p1_stamp
    if ok and not g.size[ngo.VB]:
        _darksoft_split(g, ff)
    return ok and sizes_ok(g.size)


def read_header(path):
    """the file's whole header, of at least its size; None: none"""
    st = plat.stat(path)
    try:
        with open(path, 'rb') as f:
            data = f.read(ngo.HEADER)
    except OSError:
        return None
    if st is None or len(data) < 108:
        return None
    h = ngo.Header.unpack(data)
    return h if h.check() and st.size >= h.total else None


def _probe_copy(g, ff):
    """main.cpp probeNgo(): a folder with only the copy, its header whole and
    of the folder's name; a set the table does not know takes its title,
    year and maker from the folder's romset.xml (names_xml())"""
    p = _find_in(g.path, g.name + '.NGO')
    h = read_header(p) if p else None
    if h is None or not _ieq(h.set_name, g.name):
        return False
    g.size, g.stamp = list(h.size), list(h.src_stamp)
    g.set = h.set_name
    g.copy_only = True
    if g.id < 0 and ff is not None and ff.romset_file:
        x = _read_text(os.path.join(g.path, ff.romset_file), 64 * 1024)
        rs = ngo.romset(x) if x is not None else None
        if rs and rs['title']:
            _names(g, rs['title'], rs['year'], rs['maker'])
    return sizes_ok(g.size)


def _xml_value(v, n):
    """a value for romset.xml: the board's reader takes it to the next '"'
    and the tag to the next '>'"""
    return _cut(v.replace('"', "'").replace('<', '-').replace('>', '-'), n)


def names_xml(g):
    """ngt_names_xml(): the romset.xml for the folder of g's copy when the
    table does not know the set and its source gives a title (picoNeoGeo
    takes the title, maker and year of a folder with only the copy from it),
    else None"""
    if g.id >= 0 or not g.set or not g.title or g.title == g.set:
        return None
    return ('<romsets>\n'
            '  <!-- ngoTool: the title, maker and year picoNeoGeo shows for the copy beside it -->\n'
            '  <romset name="%s" altname="%s" publisher="%s" year="%s" />\n'
            '</romsets>\n' % (g.set, _xml_value(g.title, 64), _xml_value(g.maker, 48),
                               _xml_value(g.year, 8)))


# --- MAME's sets ---------------------------------------------------------------------

def _mame_where(g, extra):
    """main.cpp mameWhere(): the set's zip or folder, then its parent's zip or
    folder beside it"""
    g.where = [g.path, '']
    if g.id >= 0 and tables.GAMES[g.id][4] >= 0:
        pn = tables.GAMES[tables.GAMES[g.id][4]][0]
        root = os.path.dirname(g.path) or '.'
        names = plat.listdir(root) or []
        for is_dir in (False, True):
            want = pn if is_dir else pn + '.zip'
            for n in names:
                p = os.path.join(root, n)
                st = plat.stat(p)
                if _ieq(n, want) and p != g.path and st is not None and st.dir == is_dir:
                    g.where[1] = p
                    break
            if g.where[1]:
                break
    g.where += list(extra or ())[:2]


def _mame_open(g, probe):
    count = tables.GAMES[g.id][7] if g.id >= 0 else 0
    # as main.cpp mameOpen(), but an encrypted set (no steps in the table) is
    # refused by name instead of read by its files' usual names
    kind = mame.NONE
    if g.id >= 0:
        k = tables.GAMES[g.id][8]
        kind = k if count else (mame.LATER if k == mame.LATER else mame.NONE)
    first = tables.GAMES[g.id][6] if count else 0
    return mame.Mame(first, count, kind, [w for w in g.where if w], probe)


def _probe_mame(g, extra, keep=False):
    """main.cpp probeMame(): its files all there, its sizes as the machine
    takes them. A set the table does not have takes its name from its
    neogeo.xml, and the title, year and maker too, else its folder's or zip's
    name. keep: the set stays open (returned)."""
    _mame_where(g, extra)
    m = _mame_open(g, True)
    try:
        g.size, g.stamp = m.sizes()
        named = g.name if g.form == MAMEDIR else g.set
        if g.id < 0 and m.name:
            named = m.name
            g.id = find_set(named)
            _name_set(g, named)
        _table_names(g)
        if g.id < 0 and m.title:
            _names(g, m.title.split(' / ', 1)[0], m.year, m.maker)
        if not g.set and named and len(ngo.name_bytes(named)) >= 16:
            raise _Err("the set's name %s is too long (15 letters at most)" % named)
        if not g.set:
            raise _Err('no set name: name it after its set (letters, digits and _, 15 at most)')
        if not sizes_ok(g.size):
            raise _Err('too large for this board')
    except Exception:
        m.close()
        raise
    if keep:
        return m
    m.close()
    return None


def _probe_zip(path, name, opts):
    """main.cpp probeZip(): the games a zip holds - a MAME set, known by the
    zip's name, its neogeo.xml or its files' names, and in a merged set's zip
    its clones too. neogeo.zip and the BIOS zips are not games."""
    if not (len(name) >= 5 and _low(name).endswith('.zip')) or _ieq(name, 'neogeo.zip') or has_word(name, 'bios'):
        return []
    if len(ngo.name_bytes(name)) >= 80:
        raise _Err('the name is too long')
    z = Game()
    z.form, z.name, z.path = ZIP, name, path
    stem = name[:-4]
    want = opts.get('set')
    if want:
        stem = want
    z.id = find_set(stem) if len(name) - 4 < 24 or want else -1
    if z.id >= 0:
        _name_set(z, stem)
    elif set_like_name(stem):
        z.set = stem.lower()  # a homebrew zip's name (its neogeo.xml's wins)
    m = _probe_mame(z, opts.get('extra'), keep=True)
    games = [z]
    try:
        parent = z.id
        if not want and parent >= 0:
            for c, e in enumerate(tables.GAMES):
                if len(games) >= opts.get('max', 64):
                    break
                if e[4] != parent or not e[7] or not m.holds(e[6], e[7]):
                    continue
                k = Game()
                k.form, k.id, k.name, k.path = ZIP, c, name, path
                _name_set(k, e[0])
                try:
                    _probe_mame(k, None)
                    games.append(k)
                except (_Err, MameError):
                    pass
    finally:
        m.close()
    return games


def _probe_neo(path, name):
    """main.cpp probeNeo(): its header, its set's name from its own name, the
    sizes as the machine takes them"""
    g = Game()
    if len(ngo.name_bytes(name)) >= 80:
        raise _Err('the name is too long')
    s = ngo.neo_set_name(name)
    if not s:
        raise _Err('no set name: name it "<title> (<set>).neo" (15 letters at most)')
    st = plat.stat(path)
    info = None
    try:
        with open(path, 'rb') as f:
            hdr = f.read(128)
        if st is not None and st.size <= 0xffffffff:
            info = ngo.neo_parse(hdr, st.size)
    except OSError:
        pass
    if info is None:
        raise _Err("not a cartridge's .neo file")
    g.form, g.name, g.path = NEO, name, path
    g.id = find_set(s)
    _name_set(g, s)
    for r in range(ngo.REGIONS):
        g.size[r] = info.size[r]
        g.neo_ofs[r] = info.ofs[r]
        g.stamp[r] = st.stamp if info.size[r] else 0
    _table_names(g)
    if g.id < 0 and info.name:
        _names(g, info.name, str(info.year), info.maker)
    if g.id >= 0 and g.size[ngo.P] >= mame.PATCH_BYTES and mame.patch_needed(tables.GAMES[g.id][8]):
        g.patch_kind = tables.GAMES[g.id][8]
    if not sizes_ok(g.size):
        raise _Err('too large for this board')
    return [g]


def probe(path, set_name=None, extra=(), max_games=64):
    """ngt_probe(): the games of path, one entry of a folder of ROMs (a
    folder, a .neo file or a zip; a merged zip may hold clones too), and why
    there are none ('' for an entry that is no game at all)"""
    opts = {'set': set_name, 'extra': extra, 'max': max_games}
    name = os.path.basename(os.path.normpath(path))
    st = plat.stat(path)
    try:
        if st is None:
            raise _Err('not there')
        if not st.dir:
            if _low(name).endswith('.neo'):
                return _probe_neo(path, name), ''
            return _probe_zip(path, name, opts), ''
        if _ieq(name, 'menu'):
            return [], ''  # the Darksoft cartridge's own menu
        if len(ngo.name_bytes(name)) >= 24:
            raise _Err('the name is too long (23 letters at most)')
        g = Game()
        g.name, g.path = name, path
        g.id = find_set(set_name or name)
        _name_set(g, set_name or name)
        _table_names(g)
        ff = _list_folder(path, name)
        if ff is not None and not set_name and _probe_darksoft(g, ff):
            g.form = DARKSOFT
            if not g.set:
                raise _Err("the folder's name %s is too long for the copy (15 letters at most)" % name)
            return [g], ''
        # MAME's files unpacked (not when there is nothing but the copy), or only the copy
        merr = 'no files'
        g.form = MAMEDIR
        g.vb_split = g.p1_ofs = 0
        if ff is None or ff.others:
            try:
                _probe_mame(g, extra)
                return [g], ''
            except (_Err, MameError) as x:
                merr = str(x)
        g.form = DARKSOFT
        if (ff is None or ff.ngo) and _probe_copy(g, ff):
            return [g], ''
        raise _Err('neither Darksoft\'s files nor a MAME set (%s)' % merr)
    except (_Err, MameError) as x:
        return [], str(x)


# --- Making the copy -----------------------------------------------------------------

class _Reader:
    """main.cpp ngoReadFile(), ngoRead(): a region whole from its source"""

    def __init__(self, g):
        self.g = g
        self.ff = None
        self.m = None
        if g.form in (MAMEDIR, ZIP):
            self.m = _mame_open(g, False)
        elif g.form == DARKSOFT:
            self.ff = _list_folder(g.path, g.name)
            if self.ff is None:
                raise _Err('Its files could not be read.')

    def close(self):
        if self.m:
            self.m.close()

    def _file(self, path, ofs, n):
        with open(path, 'rb') as f:
            f.seek(ofs)
            data = f.read(n)
        if len(data) != n:
            raise OSError('short')
        return data

    def __call__(self, r):
        g = self.g
        if self.m:
            return self.m.read(r)
        n = g.size[r]
        if g.form == NEO:
            data = self._file(g.path, g.neo_ofs[r], n)
            if r == ngo.P and g.patch_kind:
                data = bytearray(data)
                head = bytearray(data[:mame.PATCH_BYTES])
                mame.patch_program(g.patch_kind, head)
                data[:mame.PATCH_BYTES] = head
            return (data, True) if r == ngo.C else data
        ff = self.ff
        if r == ngo.VB and g.vb_split:
            return self._file(os.path.join(g.path, ff.file[ngo.VA]), g.vb_split, n)
        if r == ngo.P and g.p1_ofs:
            return (self._file(os.path.join(g.path, ff.file[ngo.P]), 0, g.p1_ofs) +
                    self._file(os.path.join(g.path, ff.p1_file), 0, n - g.p1_ofs))
        return self._file(os.path.join(g.path, ff.file[r]), 0, n)


def make(g, out, progress=None):
    """ngt_make(): g's copy at out (its folder there): the header written
    last. (None, header) when done, else (what went wrong, header); the copy
    is then removed."""
    h = ngo.layout(g.set, g.size, g.stamp)
    if g.copy_only:
        return 'it is a copy already', h
    st = plat.stat(out)
    old = st.size if st is not None and not st.dir else 0
    room = plat.free_space(os.path.dirname(out) or '.')
    if room is not None and room + old < h.total + 64 * 1024:
        return 'no room for its copy (%u MB, %u MB free)' % (h.total >> 20, (room + old) >> 20), h
    try:
        reader = _Reader(g)
    except MameError as x:
        return str(x) or 'Its files could not be read.', h
    except _Err as x:
        return str(x), h
    failed = None
    done = False
    try:
        f = open(out, 'wb')
    except OSError:
        reader.close()
        return 'Its copy could not be made.', h
    try:
        def read(r):
            try:
                return reader(r)
            except OSError:
                raise _Err('Its files could not be read.')

        def write(ofs, data):
            try:
                f.seek(ofs)
                f.write(data)
                if ofs == 0:
                    f.flush()
            except OSError:
                raise _Err('Its copy could not be written.')

        ngo.make(h, read, write, progress)
        done = True
    except ngo.Stopped:
        failed = STOPPED
    except MameError as x:
        failed = str(x) or 'Its files could not be read.'
    except _Err as x:
        failed = str(x)
    except MemoryError:
        failed = 'out of memory'
    finally:
        reader.close()
        try:
            f.close()
        except OSError:
            failed = failed or 'Its copy could not be written.'
        if failed or not done:
            try:
                os.remove(out)  # no header, so no copy (also on Ctrl-C): not left behind
            except OSError:
                pass
    return failed, h


def current(g, out):
    """out is g's copy and current: whole, of g's set, the same sizes and stamps"""
    h = read_header(out)
    return h is not None and _ieq(h.set_name, g.set) and h.same_source(g.size, g.stamp)


# --- A folder of ROMs ----------------------------------------------------------------

def scan(root, all_entries=False, log=None):
    """ngt_scan(): root's entries probed, their games; a set found twice kept
    in the lower form (all_entries: each one). None: root cannot be read."""
    names = plat.listdir(root)
    if names is None:
        return None
    out = []
    for n in names:
        found, err = probe(os.path.join(root, n))
        if not found and err and log:
            log('%s: %s' % (n, err))
        for g in found:
            j = None if all_entries else next((i for i, o in enumerate(out) if _ieq(o.set, g.set)), None)
            if j is not None:
                if log:
                    log('%s: the set %s is there already' % (n, g.set))
                if g.form < out[j].form:
                    out[j] = g
                continue
            out.append(g)
    return out
