"""MAME's sets as the copy's regions (ngmame.h, ngmame.c), by the board's
rules: the steps from MAME's software list (tables.py), a zip's neogeo.xml,
or the files' usual names; files found in the set's zip or folder, then its
parent's (in a zip by CRC and size, in a folder by name); every file's CRC
checked. The error texts are the board's.

The board reads the files through small windows; here a region is put
together whole, in memory, from its files.
"""
import os
import zipfile
import zlib

from . import ngo, plat, tables

NONE, PLAIN, KOF98, MSLUGX, LATER = range(5)  # enum ng_mame_kind
FILE, BYTE16, BYTE32, CONTINUE, IGNORE, FILL = range(6)  # enum ng_mame_load
MAX_WHERE, MAX_STEPS, MAX_FILES, NAME_LEN, XML_MAX, POOL = 4, 96, 64, 64, 65536, 4096
PATCH_BYTES = 0x100000


class MameError(Exception):
    pass


def _low(s):
    """lower case as C's strcasecmp() takes it: ASCII only"""
    return s.translate(_LOWER)


_LOWER = {c: c + 32 for c in range(65, 91)}


def _ieq(a, b):
    return len(a) == len(b) and _low(a) == _low(b)


def _base(p):
    return p.rsplit('/', 1)[-1]


class _Entry:
    __slots__ = ('name', 'crc', 'size', 'comp', 'method', 'stamp', 'info')


class _Where:
    def __init__(self, path):
        self.path = path
        self.zip = len(path) > 4 and _low(path[-4:]) == '.zip'
        self.stamp = 0
        self.e = []
        self.zf = None


class _File:
    def __init__(self, name, crc, size):
        self.name, self.crc, self.size = name or '', crc, size
        self.where = self.entry = -1


class _Step:
    __slots__ = ('region', 'load', 'stride', 'file', 'ofs', 'size', 'fpos', 'value')


# --- The steps' text sources: a neogeo.xml, as ngmame.c parses it --------------------

def _attr(x, t, key, n):
    """attribute key of the tag at t (up to its '>'), n - 1 characters at
    most; None: none"""
    end = x.find('>', t)
    if end < 0:
        return None
    kl = len(key)
    p = x.find(key + '="', t + 1, end)
    while 0 <= p < end:
        if x[p - 1] in ' \t\n\r':
            v = p + kl + 2
            q = x.find('"', v)
            if q < 0 or q > end:
                return None
            return x[v:q][:n - 1]
        p = x.find(key + '="', p + 1, end)
    return None


_ENT = (('&amp;', '&'), ('&lt;', '<'), ('&gt;', '>'), ('&quot;', '"'), ('&apos;', "'"))


def _element(x, p, end, tag, n):
    """<tag>text</tag> within [p, end), the basic entities decoded"""
    a = x.find('<%s>' % tag, p)
    if a < 0 or a > end:
        return ''
    b = x.find('</%s>' % tag, a)
    if b < 0 or b > end:
        return ''
    a += len(tag) + 2
    out = []
    while a < b and len(out) + 1 < n:
        for e, ch in _ENT:
            if x.startswith(e, a):
                out.append(ch)
                a += len(e)
                break
        else:
            out.append(x[a])
            a += 1
    return ''.join(out)


class Mame:
    """ngm_t: a set's files, ready to be read"""

    def __init__(self, first, count, kind, where, probe):
        """ngm_open(). MameError when they are not all there or cannot be read."""
        self.err = ''
        self.kind = kind
        self.where, self.file, self.step = [], [], []
        self.size = [0] * ngo.REGIONS
        self.stamp = [0] * ngo.REGIONS
        self.name = self.title = self.year = self.maker = ''
        self.pool_n = 0
        self._data = {}
        try:
            if not self._open(first, count, where, probe):
                raise MameError(self.err)
        except MameError:
            self.close()
            raise

    def fail(self, what, name=None):
        if not self.err:
            self.err = '%s: %s' % (name, what) if name is not None else what
        return False

    def close(self):
        for w in self.where:
            if w.zf:
                w.zf.close()
                w.zf = None
        self._data = {}

    # --- where the files are -------------------------------------------------

    def _zip_dir(self, w):
        st = plat.stat(w.path)
        if st is None or st.dir or st.size > 0xffffffff:
            return False
        w.stamp = st.stamp
        try:
            w.zf = zipfile.ZipFile(w.path)
            for info in w.zf.infolist():
                if not info.filename or info.filename.endswith('/'):
                    continue  # a folder
                e = _Entry()
                e.name = info.filename[:NAME_LEN - 1]  # as the board keeps it
                e.crc, e.size, e.comp = info.CRC, info.file_size, info.compress_size
                e.method, e.stamp, e.info = info.compress_type, w.stamp, info
                w.e.append(e)
        except (OSError, zipfile.BadZipFile, ValueError, EOFError):
            if w.zf:
                w.zf.close()
                w.zf = None
            return False
        return True

    def _folder_list(self, w):
        names = plat.listdir(w.path)
        if names is None:
            return False
        for n in names:
            st = plat.stat(os.path.join(w.path, n))
            if st is None or st.dir or st.size > 0xffffffff or len(ngo.name_bytes(n)) >= NAME_LEN:
                continue
            e = _Entry()
            e.name, e.crc, e.size, e.comp, e.method, e.stamp, e.info = n, 0, st.size, 0, 0, st.stamp, None
            w.e.append(e)
        return True

    def _find_file(self, f):
        """in a zip by its CRC and size (or its name when the CRC is not
        known), in a folder by its name, else by its name without the
        extension and its size when only one file has those"""
        fname = _base(f.name)
        for i, w in enumerate(self.where):
            for j, e in enumerate(w.e):
                if w.zip and f.crc:
                    hit = e.crc == f.crc and e.size == f.size
                else:
                    hit = fname and _ieq(_base(e.name), fname) and (not f.size or e.size == f.size)
                if hit:
                    f.where, f.entry = i, j
                    return True
        dot = fname.rfind('.')
        stem = fname[:dot] if dot >= 0 else fname
        for i, w in enumerate(self.where):
            if not stem or w.zip:
                continue
            hits = [j for j, e in enumerate(w.e)
                    if _ieq(e.name[:e.name.rfind('.')] if '.' in e.name else e.name, stem) and e.size == f.size]
            if len(hits) == 1:
                f.where, f.entry = i, hits[0]
                return True
        return False

    # --- the steps -----------------------------------------------------------

    def _pool(self, s):
        n = len(ngo.name_bytes(s))
        if self.pool_n + n + 1 > POOL:
            return ''
        self.pool_n += n + 1
        return s

    def _add_step(self, region, load, ofs, size, crc, name):
        if len(self.step) == MAX_STEPS:
            return self.fail('too many files')
        s = _Step()
        s.region, s.load, s.ofs, s.size, s.file, s.stride, s.fpos, s.value = region, load, ofs, size, -1, 1, 0, 0
        if load == FILL:
            s.value = crc
        elif load in (CONTINUE, IGNORE):
            last = next((t for t in reversed(self.step) if t.file >= 0), None)
            if last is None:
                return self.fail('a piece without its file')
            f = self.file[last.file]
            s.file, s.stride, s.fpos = last.file, last.stride, f.size
            f.size += size
        else:
            if len(self.file) == MAX_FILES:
                return self.fail('too many files')
            self.file.append(_File(name, crc, size))
            s.file = len(self.file) - 1
            s.stride = 2 if load == BYTE16 else 4 if load == BYTE32 else 1
        self.step.append(s)
        return True

    def _table_steps(self, first, count):
        if first < 0 or count <= 0 or first + count > len(tables.STEPS):
            return self.fail('no such set in the table')
        for crc, ofs, size, name, region, load in tables.STEPS[first:first + count]:
            if not self._add_step(region, load, ofs, size, crc, name):
                return False
        return True

    def _xml_steps(self, x):
        """the first <software> of a neogeo.xml"""
        sw = x.find('<software')
        sw_end = x.find('</software>', sw) if sw >= 0 else -1
        if sw < 0 or sw_end < 0:
            return self.fail('no <software> in it', 'neogeo.xml')
        self.name = _attr(x, sw, 'name', 24) or ''
        self.title = _element(x, sw, sw_end, 'description', 80)
        self.year = _element(x, sw, sw_end, 'year', 8)
        self.maker = _element(x, sw, sw_end, 'publisher', 48)
        areas = {'maincpu': ngo.P, 'audiocpu': ngo.M1, 'fixed': ngo.S, 'sprites': ngo.C, 'ymsnd:adpcma': ngo.VA,
                 'ymsnd:adpcmb': ngo.VB}
        p = x.find('<dataarea', sw)
        while 0 <= p < sw_end:
            end = x.find('</dataarea>', p)
            area = _attr(x, p, 'name', 32)
            if end < 0 or area is None:
                return self.fail('a broken <dataarea>', 'neogeo.xml')
            if area == 'mcu':
                p = x.find('<dataarea', p + 1)
                continue
            if area not in areas:
                return self.fail('an encrypted set (not read yet)', 'neogeo.xml')
            reg = areas[area]
            last_byte16 = False  # the last file: the program's byte-wide
            q = x.find('<rom', p)
            while 0 <= q < end:
                def a(key, default, n):
                    v = _attr(x, q, key, n)
                    return default if v is None else v
                name, size, ofs = a('name', '', NAME_LEN), a('size', '', 16), a('offset', '0', 16)
                crc, flag, value, status = a('crc', '0', 16), a('loadflag', '', 24), a('value', '0', 8), a('status', '', 16)
                sz, o = ngo.strtoul(size) & 0xffffffff, ngo.strtoul(ofs) & 0xffffffff
                if flag == 'fill' or status == 'nodump':
                    ok = self._add_step(reg, FILL, o, sz, ngo.strtoul(value) & 0xffffffff, None)
                elif flag == 'ignore':
                    ok = self._add_step(reg, IGNORE, 0, sz, 0, None)
                elif flag == 'continue':
                    ok = self._add_step(reg, CONTINUE, o ^ 1 if last_byte16 else o, sz, 0, None)
                else:
                    load = None
                    if reg == ngo.P and flag == 'load16_word_swap':
                        load = FILE
                    elif reg in (ngo.P, ngo.C) and flag == 'load16_byte':
                        load = BYTE16
                    elif reg == ngo.C and flag == 'load32_byte':
                        load = BYTE32
                    elif not flag and reg not in (ngo.P, ngo.C):
                        load = FILE
                    if load is None:
                        return self.fail('a file loaded in a way not handled', name)
                    last_byte16 = reg == ngo.P and load == BYTE16
                    ok = self._add_step(reg, load, o ^ 1 if last_byte16 else o, sz,
                                        ngo.strtoul(crc, 16) & 0xffffffff, self._pool(name))
                if not ok:
                    return False
                q = x.find('<rom', q + 1)
            p = x.find('<dataarea', p + 1)
        return True

    def _name_steps(self):
        """a set without a table entry or a neogeo.xml: the usual names of its
        files in its own zip or folder (a zip's subfolders are other sets')"""
        w = self.where[0]

        def own_ext(name):
            if '/' in name:
                return None
            d = name.rfind('.')
            return name[d + 1:] if d >= 0 else None

        at = 0
        for ext in ('p1', 'p2', 'sp2'):
            for e in w.e:
                d = own_ext(e.name)
                if d is not None and _ieq(d, ext):
                    if not self._add_step(ngo.P, FILE, at, e.size, 0, self._pool(_base(e.name))):
                        return False
                    at += e.size
        for ch, region in (('s', ngo.S), ('m', ngo.M1), ('v', ngo.VA)):
            at = 0
            for i in range(1, 10):
                for e in w.e:
                    d = own_ext(e.name)
                    if d is not None and _ieq(d, '%s%d' % (ch, i)):
                        if not self._add_step(region, FILE, at, e.size, 0, self._pool(_base(e.name))):
                            return False
                        at += e.size
        at = 0
        for i in range(1, 16, 2):
            a = b = None
            for e in w.e:
                d = own_ext(e.name)
                if d is not None and _ieq(d, 'c%d' % i):
                    a = e
                if d is not None and _ieq(d, 'c%d' % (i + 1)):
                    b = e
            if a is None or b is None or a.size != b.size:
                break
            if not (self._add_step(ngo.C, BYTE16, at, a.size, 0, self._pool(_base(a.name))) and
                    self._add_step(ngo.C, BYTE16, at + 1, b.size, 0, self._pool(_base(b.name)))):
                return False
            at += 2 * a.size
        return True

    def _zip_xml(self):
        """the own zip's neogeo.xml (its first .xml), None: none"""
        w = self.where[0]
        if not w.zip:
            return None
        e = next((e for e in w.e if len(_base(e.name)) > 4 and _low(_base(e.name)[-4:]) == '.xml' and
                  e.size < XML_MAX and e.method in (0, 8)), None)
        if e is None:
            return None
        try:
            data = w.zf.read(e.info)
        except (OSError, zipfile.BadZipFile, zlib.error, EOFError):
            return None
        if zlib.crc32(data) != e.crc:
            return None
        return data.split(b'\0', 1)[0].decode('utf-8', 'surrogateescape')

    def _open(self, first, count, where, probe):
        if self.kind == LATER:
            return self.fail('an encrypted set: use its Darksoft, MiSTer or NeoSD version')
        for i, path in enumerate(where):
            if len(self.where) == MAX_WHERE:
                break
            w = _Where(path)
            if w.zip and self._zip_dir(w) or not w.zip and self._folder_list(w):
                self.where.append(w)
            elif i == 0:
                return self.fail('cannot be read', path)
        # the steps
        if count > 0:
            ok = self._table_steps(first, count)
        else:
            x = self._zip_xml()
            ok = self._xml_steps(x) if x is not None else self._name_steps()
        if not ok:
            return False
        # the files
        missing = []
        for f in self.file:
            if not self._find_file(f):
                missing.append(f.name or '?')
                continue
            w = self.where[f.where]
            if not f.crc and w.zip:
                f.crc = w.e[f.entry].crc
            if not f.size:
                f.size = w.e[f.entry].size
        if missing:
            n = len(missing)
            return self.fail('%d file%s missing: %s%s' % (n, 's' if n > 1 else '', ', '.join(missing[:3]),
                                                           ', ...' if n > 3 else ''))
        # the regions: as far as their steps load
        for s in self.step:
            if s.load == IGNORE or not s.size:
                continue
            end = s.ofs + (s.size - 1) * s.stride + 1
            self.size[s.region] = max(self.size[s.region], end)
            if s.file >= 0:
                f = self.file[s.file]
                w = self.where[f.where]
                self.stamp[s.region] = max(self.stamp[s.region], w.stamp if w.zip else w.e[f.entry].stamp)
        sz = self.size
        if not (sz[ngo.P] and sz[ngo.M1] and sz[ngo.S] and sz[ngo.C] and sz[ngo.VA]):
            return self.fail('not a whole cartridge (program, Z80, fix layer, graphics and samples)')
        if not probe and self.kind in (KOF98, MSLUGX) and sz[ngo.P] < (0x600000 if self.kind == KOF98 else 0x100000):
            return self.fail('program too small for its patch')
        return True

    # --- what the set is -----------------------------------------------------

    def sizes(self):
        """ngm_sizes(): the regions' sizes and their files' newest stamps"""
        return list(self.size), [self.stamp[r] if self.size[r] else 0 for r in range(ngo.REGIONS)]

    def holds(self, first, count):
        """ngm_holds(): the own zip holds every file of the set at first, count
        and one its own set does not use (a clone in a merged zip)"""
        if not self.where or not self.where[0].zip or first < 0 or first + count > len(tables.STEPS):
            return False
        w = self.where[0]
        steps = tables.STEPS[first:first + count]
        files = other = 0
        for i, (crc, _ofs, size, _name, _reg, load) in enumerate(steps):
            if load in (FILL, CONTINUE, IGNORE):
                continue
            for t in steps[i + 1:]:
                if t[5] in (CONTINUE, IGNORE):
                    size += t[2]
                elif t[5] != FILL:
                    break
            e = next((j for j, x in enumerate(w.e) if x.crc == crc and x.size == size), -1)
            if e < 0:
                return False
            files += 1
            own = any(f.where == 0 and f.entry == e for f in self.file)
            other |= not own
        return bool(files and other)

    # --- reading -------------------------------------------------------------

    def _read_file(self, fi):
        """a file whole, its CRC checked"""
        f = self.file[fi]
        w = self.where[f.where]
        e = w.e[f.entry]
        if w.zip:
            if e.method not in (0, 8) or (e.method == 0 and e.comp != e.size):
                raise MameError(self.fail('packed in a way not read here', e.name) or self.err)
            try:
                with w.zf.open(e.info) as z:
                    if hasattr(z, '_expected_crc'):
                        z._expected_crc = None  # checked below, with the board's words
                    data = z.read()
            except zipfile.BadZipFile:
                raise MameError(self.fail('broken zip', e.name) or self.err)
            except (zlib.error, EOFError):
                raise MameError(self.fail('broken (inflate)', e.name) or self.err)
            except OSError:
                raise MameError(self.fail('cannot be read', e.name) or self.err)
        else:
            try:
                with open(os.path.join(w.path, e.name), 'rb') as h:
                    data = h.read()
            except OSError:
                raise MameError(self.fail('cannot be opened', e.name) or self.err)
        if len(data) < f.size:
            raise MameError(self.fail('shorter than it says', e.name) or self.err)
        data = data[:f.size]
        crc = zlib.crc32(data)
        if f.crc and crc != f.crc:
            raise MameError(self.fail('wrong CRC %08x, not %08x' % (crc, f.crc), e.name) or self.err)
        return data

    def _region_src(self, r):
        """region r as its steps load it; the files it takes kept until the
        last region that takes them"""
        buf = bytearray(self.size[r])
        for s in self.step:
            if s.region != r or s.load == IGNORE or not s.size:
                continue
            if s.load == FILL:
                buf[s.ofs:s.ofs + s.size] = bytes([s.value & 0xff]) * s.size
                continue
            if s.file not in self._data:
                self._data[s.file] = self._read_file(s.file)
            piece = self._data[s.file][s.fpos:s.fpos + s.size]
            buf[s.ofs:s.ofs + (s.size - 1) * s.stride + 1:s.stride] = piece
        later = {s.file for s in self.step if s.region > r and s.file >= 0}
        for fi in list(self._data):
            if fi not in later:
                del self._data[fi]
        return buf

    def read(self, r):
        """region r whole, as ngo.make() takes it: the program patched
        (KOF98, MSLUGX), the graphics in the .neo's order ((data, True)).
        Every file's CRC is checked by the last region. MameError."""
        if self.err:
            raise MameError(self.err)
        buf = self._region_src(r)
        if r == ngo.P and self.kind == KOF98:
            pb = bytearray(buf[:0x200000])
            if not kof98_program(pb):
                raise MameError(self.fail("not the program Darksoft's patch is for", 'kof98') or self.err)
            buf = pb[:0x100000] + buf[0x200000:0x600000] + buf[0x500000:]
        elif r == ngo.P and self.kind == MSLUGX:
            pb = bytearray(buf[:0x100000])
            mslugx_program(pb)
            buf[:0x100000] = pb
        last = max(q for q in range(ngo.REGIONS) if self.size[q])
        if r == last:
            # every file read to its end, so that all their CRCs are checked
            used = {s.file for s in self.step if s.file >= 0 and s.load != IGNORE and s.size}
            for fi in range(len(self.file)):
                if fi not in used:
                    self._read_file(fi)
        return (buf, True) if r == ngo.C else buf


# --- The program's patches -------------------------------------------------------------

def _word(p, i):
    return p[2 * i] | p[2 * i + 1] << 8


def _put_word(p, i, v):
    p[2 * i] = v & 0xff
    p[2 * i + 1] = v >> 8


def kof98_program(b):
    """MAME's kof98_prot_device::decrypt_68k (BSD-3-Clause) on the first 2 MB,
    then Darksoft's patch for the protection's check. False: not the program
    it is for."""
    sec = (0x000000, 0x100000, 0x000004, 0x100004, 0x10000a, 0x00000a, 0x10000e, 0x00000e)
    pos = (0x000, 0x004, 0x00a, 0x00e)
    for i in range(0x800, 0x100000, 0x200):
        tmp = bytes(b[i:i + 0x200])

        def dst(x):
            return b[x:x + 2] if x >= 0x100000 else tmp[x - i:x - i + 2]

        for j in range(0, 0x100, 0x10):
            for k in range(0, 16, 2):
                b[i + j + k:i + j + k + 2] = dst(i + j + sec[k // 2] + 0x100)
                b[i + j + k + 0x100:i + j + k + 0x102] = dst(i + j + sec[k // 2])
            if 0x080000 <= i < 0x0c0000:
                for q in pos:
                    b[i + j + q:i + j + q + 2] = dst(i + j + q)
                    b[i + j + q + 0x100:i + j + q + 0x102] = dst(i + j + q + 0x100)
            elif i >= 0x0c0000:
                for q in pos:
                    b[i + j + q:i + j + q + 2] = dst(i + j + q + 0x100)
                    b[i + j + q + 0x100:i + j + q + 0x102] = dst(i + j + q)
        b[i:i + 2] = dst(i)
        b[i + 0x002:i + 0x004] = dst(i + 0x100000)
        b[i + 0x100:i + 0x102] = dst(i + 0x000100)
        b[i + 0x102:i + 0x104] = dst(i + 0x100100)
    if _word(b, 0xf6366 // 2) != 0x6000:
        return False
    _put_word(b, 0xf6366 // 2, 0x1c00)
    return True


def _replace_words(b, pattern, repl, at, end):
    """each word-aligned pattern starting in [0, end - len(pattern)], in
    order on the bytes as they change, its bytes from at on replaced"""
    p = b.find(pattern, 0, end)
    while p >= 0:
        if p % 2 == 0:
            b[p + at:p + at + len(repl)] = repl
        p = b.find(pattern, p + 1, end)


def mslugx_program(b):
    """older MAME's patch (mslugx_install_protection): the protection's checks
    out; Darksoft's besides: its chip's address moved to 0xe00000"""
    # word i 0x0243, i + 1 0x0001, i + 2 0x6600 (i < 0x7fffc): i + 2, i + 3 0x4e71
    _replace_words(b, b'\x43\x02\x01\x00\x00\x66', b'\x71\x4e\x71\x4e', 4, 0xffffc)
    for a in (0x3bdc, 0x3bde, 0x3be0, 0x3c0c, 0x3c0e, 0x3c10, 0x3c36, 0x3c38):
        _put_word(b, a // 2, 0x4e71)
    # word i 0x002f, i + 1 0xffe0 (i < 0x7ffff): 0x00e0, 0x0000
    _replace_words(b, b'\x2f\x00\xe0\xff', b'\xe0\x00\x00\x00', 0, 0x100000)


def patch_needed(kind):
    return kind in (KOF98, MSLUGX)


def patch_program(kind, p):
    """ngm_patch_program(): a .neo's program (its first PATCH_BYTES), patched
    as Darksoft's, unless it is already"""
    if kind == KOF98 and _word(p, 0xf6366 // 2) == 0x6000:
        _put_word(p, 0xf6366 // 2, 0x1c00)
    elif kind == MSLUGX:
        mslugx_program(p)
