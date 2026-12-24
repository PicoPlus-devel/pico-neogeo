"""ngoTool's standard pictures (ngt_pictures.h, ngt_pictures.c): the carousel
pictures released with pico-neogeo (NeoGeoMetadata.zip) installed on the SD
card, from the newest release or a zip the user has: the cartridges'
(Metadata/neogeo/images/<kind>/<c>/<set>.555) and the Neo Geo CD discs'
(Metadata/neogeocd/images/<kind>/<c>/<name of the disc's cue sheet>.555), of
each of the three kinds the carousel shows (KIND_FOLDERS). It takes whatever
files the zip holds there, the game info (info.tsv) too.

Each of the card's two folders, /metadata/neogeo and /metadata/neogeocd,
keeps ngoTool's records of its set (the board reads only the pictures' own
paths); a set the zip does not hold is left as it is:
  release.txt    the release whose set is installed ("local": from a zip file)
  installed.txt  each standard file on the card and its CRC: the files the
                 next set may replace
  picked.txt     the pictures the user picked with ngoTool.exe (one path a line)
A file that is neither the standard one nor recorded as such - picked, or
made by the user - is kept, unless the user asks to replace those too. A card
whose pictures were unpacked otherwise, by hand or by updateAll, has no
records: the files of the earlier releases' sets are known by their paths and
CRCs (released.py), and taken for standard ones. Each file is written through
a temporary name, the records last.
"""
import io
import json
import os
import re
import urllib.error
import urllib.request
import zipfile
import zlib

from . import plat
from .mame import _low
from .released import RELEASED

ASSET = 'NeoGeoMetadata.zip'
RELEASES_URL = 'https://api.github.com/repos/PicoPlus-devel/pico-neogeo/releases'
LOCAL_TAG = 'local'
USER_AGENT = 'ngoTool (pico-neogeo)'
# The zip's two sets and their folders on the card (below Metadata, case
# ignored): the cartridges' by their sets' names, and the discs' by the names
# of their cue sheets, which hold spaces, brackets, commas and the like
# (loose: the names a card's FAT takes). Each folder keeps its own records.
SETS = (('metadata/neogeo/', 'neogeo', False), ('metadata/neogeocd/', 'neogeocd', True))
DISC_SET = 1
MAX_ZIP = 64 << 20            # the set is 15 MB
MAX_LIST = 4 << 20
MAX_FILE = 4 << 20
MAX_FILES = 4096
REL_MAX = 320
LIST_TIMEOUT = 15
ZIP_TIMEOUT = 60
OWN = ('release.txt', 'installed.txt', 'picked.txt', 'online.txt')
ADD, UPDATE, CURRENT, KEEP_PICKED, KEEP_MINE = range(5)
_TAG = re.compile(r'v([0-9]{1,9})\.([0-9]{1,9})(?:\.([0-9]{1,9}))?\Z')
_PART = re.compile(r'[A-Za-z0-9_.-]{1,64}\Z')
_DEVICE = re.compile(r'(con|prn|aux|nul|com[0-9]|lpt[0-9])\Z', re.I)
_LOOSE_BAD = re.compile(r'[\x00-\x1f\x7f<>:"\\|?*]')


class Release:
    def __init__(self, tag, asset, url, size):
        self.tag, self.asset, self.url, self.size = tag, asset, url, size


class Report:
    def __init__(self):
        self.added = self.updated = self.current = self.kept = self.removed = self.left_out = 0
        self.disc_files = 0  # of the zip's files, the discs'


class _Error(Exception):
    pass


# --- Files -----------------------------------------------------------------------------

def _read_all(path, limit):
    """the whole file; None: not there, unreadable or larger than limit"""
    st = plat.stat(path)
    if st is None or st.dir or st.size > limit:
        return None
    try:
        with open(path, 'rb') as f:
            data = f.read()
    except OSError:
        return None
    return data if len(data) == st.size else None


def _file_crc(path):
    data = _read_all(path, MAX_FILE)
    return None if data is None else zlib.crc32(data)


def _write_whole(path, data):
    """path written whole through path.tmp; True: done"""
    tmp = path + '.tmp'
    try:
        with open(tmp, 'wb') as f:
            f.write(data)
        os.replace(tmp, path)
        return True
    except OSError:
        try:
            os.remove(tmp)
        except OSError:
            pass
        return False


def _find_ci(d, name):
    """d/name as d has it (case ignored: FAT ignores it, a PC's disk may
    not), else d/name"""
    low = _low(name)
    for n in plat.listdir(d) or ():
        if len(n) == len(name) and _low(n) == low:
            return os.path.join(d, n)
    return os.path.join(d, name)


def _set_dir(card, s=0):
    """the card's folder of the set (/metadata/neogeo, /metadata/neogeocd),
    there or not"""
    return _find_ci(_find_ci(card, 'Metadata'), SETS[s][1])


def _card_has_discs(card):
    """the card holds Neo Geo CD discs (/roms/neogeocd)"""
    st = plat.stat(_find_ci(_find_ci(card, 'roms'), 'neogeocd'))
    return st is not None and st.dir


# --- Records ---------------------------------------------------------------------------

def _read_lines(path):
    """the lines of a record file, without '#' lines and blanks"""
    data = _read_all(path, MAX_LIST)
    out = []
    for line in (data or b'').decode('utf-8', 'surrogateescape').split('\n'):
        s = line.rstrip('\r \t').lstrip(' \t')
        if s and s[0] != '#':
            out.append(s)
    return out


def _installed(path):
    """installed.txt: [rel, crc, seen in the new set]"""
    out = []
    for s in _read_lines(path):
        m = re.match(r'([0-9a-fA-F]{8}) (.+)', s)
        if m:
            out.append([_cut(m.group(2)), int(m.group(1), 16), False])
    return out


def _picked(path):
    """picked.txt: [rel, replaced by the standard one]"""
    return [[_cut(s), False] for s in _read_lines(path)]


def _cut(s):
    b = s.encode('utf-8', 'surrogateescape')
    return s if len(b) < REL_MAX else b[:REL_MAX - 1].decode('utf-8', 'ignore')


def _find_record(records, rel):
    low = _low(rel)
    for r in records:
        if len(r[0]) == len(rel) and _low(r[0]) == low:
            return r
    return None


def _read_tag(d):
    data = _read_all(_find_ci(d, 'release.txt'), 256)
    if data is None:
        return ''
    s = re.split(b'[\r\n]', data, 1)[0].lstrip(b' \t')[:31]
    return s.decode('utf-8', 'replace')


def card_state(card):
    """what the card holds: the tag of its cartridges' set ('' none) and the
    files the records of both sets list"""
    files = sum(len(_installed(_find_ci(_set_dir(card, s), 'installed.txt'))) for s in range(len(SETS)))
    return _read_tag(_set_dir(card)), files


# --- Releases ---------------------------------------------------------------------------

def _tag_key(tag):
    m = _TAG.match(tag) if isinstance(tag, str) else None
    return tuple(int(x or 0) for x in m.groups()) if m else None


def _is_web(url):
    return url.startswith('https://') or url.startswith('http://')


def _fetch(url, limit, timeout, progress=None):
    """url's body (or a file's, for tests). _Error(text, status)."""
    if not _is_web(url):
        data = _read_all(url, limit)
        if data is None:
            raise _Error('%s: cannot be read' % url, 0)
        return data
    req = urllib.request.Request(url, headers={'User-Agent': USER_AGENT})
    out = bytearray()
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            total = int(r.headers.get('Content-Length') or 0)
            while True:
                chunk = r.read(65536)
                if not chunk:
                    break
                if len(out) + len(chunk) > limit:
                    raise _Error('the answer is too large', 0)
                out += chunk
                if progress and progress(len(out), total):
                    raise _Error('stopped', 0)
    except urllib.error.HTTPError as e:
        raise _Error('HTTP %d %s' % (e.code, e.reason), e.code)
    except urllib.error.URLError as e:
        raise _Error(str(e.reason), 0)
    except (OSError, ValueError) as e:
        raise _Error(str(e) or 'no answer', 0)
    return bytes(out)


def latest():
    """the newest release (vN.N or vN.N.N) that holds the set. The
    environment's NGT_RELEASES and NGT_ASSET name another list and asset, for
    tests (NGT_RELEASES may be a file). _Error."""
    list_url = os.environ.get('NGT_RELEASES') or RELEASES_URL
    asset_name = os.environ.get('NGT_ASSET') or ASSET
    try:
        text = _fetch(list_url, MAX_LIST, LIST_TIMEOUT)
    except _Error as e:
        why, status = e.args
        if status == 404:
            raise _Error('the releases cannot be read (HTTP 404: the repository is private or gone): '
                         'install from a zip file instead')
        if status in (403, 429):
            raise _Error('GitHub refuses more questions for now (HTTP %d; it answers 60 an hour): '
                         'try again later, or install from a zip file' % status)
        raise _Error('the releases cannot be read: %s' % why)
    try:
        releases = json.loads(text.decode('utf-8'))
    except ValueError:
        releases = None
    if not isinstance(releases, list):
        raise _Error('the answer is not a list of releases')
    best = None
    for r in releases:
        tag = r.get('tag_name') if isinstance(r, dict) else None
        key = _tag_key(tag)
        # the workflow does not mark a trial such as v0.2-alpha as a
        # prerelease: the tag's form sets it apart
        if not key or r.get('draft') is True or r.get('prerelease') is True or (best and key <= best[0]):
            continue
        assets = r.get('assets')
        for a in assets if isinstance(assets, list) else ():
            name = a.get('name') if isinstance(a, dict) else None
            url, state, size = (a.get('browser_download_url'), a.get('state'), a.get('size')) if name else (None,) * 3
            if (name != asset_name or len(name.encode()) >= 64 or not isinstance(url, str) or
                    (state is not None and state != 'uploaded') or isinstance(size, bool) or
                    not isinstance(size, (int, float)) or not 0 <= size <= MAX_ZIP or len(url.encode()) >= 1024 or
                    (_is_web(list_url) and not url.startswith('https://'))):
                continue
            best = (key, Release(tag, name, url, int(size)))
            break
    if not best:
        raise _Error('no release holds %s yet' % asset_name)
    return best[1]


# --- Installing -------------------------------------------------------------------------

def _safe_rel(rel, loose=False):
    """a path below the set's folder that may be written, 6 deep at most, no
    part a device name of Windows. Strict (the cartridges' set): parts of
    letters, digits, _ - and . (not first), 64 at most. Loose (the discs'):
    parts of up to 255 bytes of UTF-8 without Windows' forbidden characters,
    not starting with a space or a dot, not ending with a space or a dot
    (Windows drops those), the whole not starting with '#' (a comment in the
    records)."""
    if len(rel.encode('utf-8', 'surrogateescape')) >= REL_MAX:
        return False
    if loose:
        try:
            rel.encode('utf-8')
        except UnicodeEncodeError:
            return False
        if rel[:1] == '#':
            return False
    parts = rel.split('/')
    if len(parts) > 6:
        return False
    for p in parts:
        if loose:
            if (not p or len(p.encode('utf-8')) > 255 or p[0] in ' .' or p[-1] in ' .' or
                    _LOOSE_BAD.search(p)):
                return False
        elif not _PART.match(p) or p[0] == '.':
            return False
        if _DEVICE.match(p.split('.', 1)[0].rstrip(' ')):  # "CON .555" is CON to Windows
            return False
    return True


def _zip_name(info):
    """the entry's name as its bytes say (UTF-8 when the zip marks it so,
    else CP437, as zipfile reads them) taken as UTF-8, as ngoTool.exe takes
    them; None: they are not"""
    try:
        raw = info.filename.encode('utf-8' if info.flag_bits & 0x800 else 'cp437')
        return raw.decode('utf-8')
    except (UnicodeEncodeError, UnicodeDecodeError):
        return None


def _place(d, rels):
    """each path's place on the card: its folders and name as the card has
    them (case ignored), else as the zip has them"""
    out = []
    last, where, names = None, None, []
    for rel in rels:
        folder, _, file = rel.rpartition('/')
        if folder != last:
            last, where = folder, d
            for part in folder.split('/') if folder else ():
                where = _find_ci(where, part)
            names = plat.listdir(where) or []
        low = _low(file)
        hit = next((n for n in names if len(n) == len(file) and _low(n) == low), file)
        out.append(os.path.join(where, hit))
    return out


def _write_records(d, entries, picked, picked_changed, tag):
    lines = ['# ngoTool: the standard pictures on this card and their CRCs (the files the next set\n'
             '# may replace; any other file is yours and is kept)\n']
    lines += ['%08x %s\n' % (e['crc'], e['rel']) for e in entries if e['action'] in (ADD, UPDATE, CURRENT)]
    if not _write_whole(_find_ci(d, 'installed.txt'), ''.join(lines).encode('utf-8', 'surrogateescape')):
        return False
    if picked_changed:
        lines = ['# ngoTool: the pictures you picked; the standard set does not replace them\n']
        lines += ['%s\n' % p[0] for p in picked if not p[1]]
        if not _write_whole(_find_ci(d, 'picked.txt'), ''.join(lines).encode('utf-8', 'surrogateescape')):
            return False
    return _write_whole(_find_ci(d, 'release.txt'), (tag + '\n').encode('utf-8', 'surrogateescape'))


class _Room:
    """the room files take that are written one after another, sorted by path
    (ngt_pictures.c room_t)"""

    def __init__(self, path):
        self.disk, self.need = plat.Disk(path), plat.Need()
        self.parent = ''  # the last file's folder
        self.extra = 0    # the largest file, for a moment there beside the one it replaces
        self.records = 0  # ngoTool's own files

    def add(self, path, size):
        room = self.disk.on_disk(size)
        self.extra = max(self.extra, room)
        st = plat.stat(path)
        if st is not None and not st.dir:
            room -= self.disk.on_disk(st.size)
        # the folders not there yet; those the last file is in too are counted already
        up = os.path.dirname(path)
        while up and not (self.parent + os.sep).startswith(up + os.sep) and plat.stat(up) is None:
            room += self.disk.cluster
            up = os.path.dirname(up)
        self.parent = os.path.dirname(path)
        self.need.add(room)

    def add_records(self, size):
        """a set's records: one of size bytes, two small ones"""
        self.records += self.disk.on_disk(size + 256) + 2 * self.disk.cluster

    def short(self):
        """'' when there is room, else what is missing"""
        if not self.need.n or self.disk.free is None:
            return ''
        every = self.need.total(self.disk) + self.extra + self.records
        if self.disk.free >= every:
            return ''
        return 'not enough free space: %d MB needed, %d MB free' % ((every + (1 << 20) - 1) >> 20,
                                                                    self.disk.free >> 20)


def install(card, data, tag, replace_mine, log):
    """the set in data onto the card; tag: its release, or LOCAL_TAG.
    replace_mine: the user's pictures are replaced too. (None, report) when
    done, else (what went wrong, report): the card as it was or with some
    files of the set written."""
    rep = Report()
    st = plat.stat(card)
    if st is None or not st.dir:
        return '%s: no such folder' % card, rep
    try:
        z = zipfile.ZipFile(io.BytesIO(data))
        infos = z.infolist()
    except (zipfile.BadZipFile, OSError, ValueError, EOFError):
        return 'not a zip file', rep
    entries = []
    for info in infos:
        name = info.filename
        if name.endswith('/'):
            continue
        s = next((k for k, (zd, _, _) in enumerate(SETS) if _low(name[:len(zd)]) == zd), None)
        rel = name[len(SETS[s][0]):] if s is not None else name
        if s is None or any(_low(rel) == o for o in OWN):
            rep.left_out += 1
            continue
        if SETS[s][2]:
            utf8 = _zip_name(info)
            rel = utf8[len(SETS[s][0]):] if utf8 is not None else None
        if rel is None or not _safe_rel(rel, SETS[s][2]):
            return 'not a picture set: it holds a name not taken (%s)' % name, rep
        if (info.compress_type not in (0, 8) or info.flag_bits & 1 or info.file_size > MAX_FILE or
                len(entries) == MAX_FILES):
            return 'not a picture set: %s is packed in a way not read, or too large' % name, rep
        entries.append(dict(info=info, set=s, rel=rel, crc=info.CRC, size=info.file_size))
    if not entries:
        return 'not a picture set: the zip holds nothing in Metadata/neogeo/ or Metadata/neogeocd/', rep
    entries.sort(key=lambda e: (e['set'], e['rel'].encode('utf-8', 'surrogateescape')))
    rep.disc_files = sum(1 for e in entries if e['set'] == DISC_SET)
    # what the card has; a set the zip does not hold is left as it is
    sets = []  # (set, its folder, its entries, installed, picked, [picked changed])
    web = []  # each set's online.txt
    for s in range(len(SETS)):
        es = [e for e in entries if e['set'] == s]
        if es:
            d = _set_dir(card, s)
            sets.append((s, d, es, _installed(_find_ci(d, 'installed.txt')), _picked(_find_ci(d, 'picked.txt')),
                         [False]))
            web.append([r for r in map(_online_line, _read_lines(_find_ci(d, 'online.txt'))) if r])
    room = _Room(card)
    for (s, d, es, installed, picked, picked_changed), online in zip(sets, web):
        for e, path in zip(es, _place(d, [e['rel'] for e in es])):
            e['path'] = path
        room.add_records(sum(len(e['rel'].encode('utf-8', 'surrogateescape')) + 10 for e in es))
        for e in es:
            was, pick = _find_record(installed, e['rel']), _find_record(picked, e['rel'])
            fetched = _find_record(online, e['rel'])
            if was:
                was[2] = True
            there = plat.stat(e['path']) is not None
            crc = _file_crc(e['path']) if there else None
            if not there:
                e['action'] = ADD
            elif crc is not None and crc == e['crc']:
                e['action'] = CURRENT
            elif replace_mine or (crc is not None and not pick and was and was[1] == crc):
                e['action'] = UPDATE
            elif (crc is not None and not pick and not (fetched and fetched[1] == crc) and
                    (SETS[s][1] + '/' + _low(e['rel']), crc) in RELEASED):
                e['action'] = UPDATE
            else:
                e['action'] = KEEP_PICKED if pick else KEEP_MINE
            if pick and replace_mine:  # also when it is the standard one already
                pick[1] = picked_changed[0] = True  # the standard one from now on
            if e['action'] in (ADD, UPDATE):
                room.add(e['path'], e['size'])
    if room.short():
        return room.short(), rep
    # the files
    for e in entries:
        if e['action'] in (KEEP_PICKED, KEEP_MINE):
            log('kept, %s: %s' % ('picked by you' if e['action'] == KEEP_PICKED else 'your own', e['rel']))
            rep.kept += 1
            continue
        if e['action'] == CURRENT:
            rep.current += 1
            continue
        try:
            body = z.read(e['info'])
        except (zipfile.BadZipFile, zlib.error, OSError, EOFError, NotImplementedError):
            body = None
        if body is None or len(body) != e['size'] or zlib.crc32(body) != e['crc']:
            return '%s: broken in the zip' % e['rel'], rep
        if not plat.mkdirs(os.path.dirname(e['path'])) or not _write_whole(e['path'], body):
            return '%s: cannot be written' % e['path'], rep
        if e['action'] == ADD:
            rep.added += 1
        else:
            rep.updated += 1
    for s, d, es, installed, picked, picked_changed in sets:
        # the standard files the set no longer has, unchanged
        for rel, crc, seen in installed:
            if seen or not _safe_rel(rel, SETS[s][2]) or _find_record(picked, rel):
                continue
            path = _place(d, [rel])[0]
            if _file_crc(path) == crc:
                try:
                    os.remove(path)
                except OSError:
                    continue
                log('removed, no longer in the set: %s' % rel)
                rep.removed += 1
        if not _write_records(d, es, picked, picked_changed[0], tag):
            return '%s: its records cannot be written' % d, rep
    return None, rep


# --- The whole update -------------------------------------------------------------------

def update(card, zip_path, force, replace_mine, log, progress=None):
    """the whole update, its lines to log: from zip_path when given, else from
    the newest release unless the card has its set (force: every file checked
    anyway). 1: installed; 0: the card has the set; -1: failed (the reason
    logged)."""
    tag, files = card_state(card)
    disc_tag = _read_tag(_set_dir(card, DISC_SET))
    if not tag:
        log('Standard pictures installed: none')
    elif tag == LOCAL_TAG:
        log('Standard pictures installed: from a zip file (%d files)' % files)
    else:
        log('Standard pictures installed: %s (%d files)' % (tag, files))
    source = LOCAL_TAG
    if zip_path:
        log('From %s' % zip_path)
        data = _read_all(zip_path, MAX_ZIP)
        if data is None:
            log('%s: cannot be read' % zip_path)
            return -1
    else:
        try:
            rel = latest()
        except _Error as e:
            log(e.args[0])
            return -1
        log('Newest release: %s (%s, %.1f MB)' % (rel.tag, rel.asset, rel.size / 1048576.0))
        # a card with discs also needs the discs' pictures of that release (an
        # earlier ngoTool installed only the cartridges'; a release before
        # v0.2 has none, and is then downloaded again each time)
        if not force and tag == rel.tag and (disc_tag == rel.tag or not _card_has_discs(card)):
            log('The pictures of %s are already installed.' % rel.tag)
            return 0
        log('Downloading %s of %s' % (rel.asset, rel.tag))
        try:
            data = _fetch(rel.url, MAX_ZIP, ZIP_TIMEOUT, progress)
        except _Error as e:
            log('%s: %s' % (rel.asset, e.args[0]))
            return -1
        if len(data) != rel.size:
            log('%s: %u bytes received, the release says %u' % (rel.asset, len(data), rel.size))
            return -1
        source = rel.tag
    err, rep = install(card, data, source, replace_mine, log)
    if rep.left_out:
        log('%d files of the zip left out (outside Metadata/neogeo/ and Metadata/neogeocd/)' % rep.left_out)
    if err:
        log(err)
        return -1
    log('Pictures %s: %d added, %d updated, %d current, %d kept as yours, %d removed' % (
        source if source != LOCAL_TAG else 'from the zip file', rep.added, rep.updated, rep.current, rep.kept,
        rep.removed))
    if rep.disc_files:
        log('Of them %d of Neo Geo CD discs, in Metadata/neogeocd' % rep.disc_files)
    return 1


# --- Online pictures for every game of a card ------------------------------------------

_O_WRITE, _O_HAS = range(2)


class OnlineReport:
    def __init__(self):
        self.games = 0     # the cartridges and discs found
        self.written = 0   # that got their online picture
        self.kept = 0      # whose picture was kept (not all_)
        self.none = 0      # of which libretro-thumbnails has no such picture
        self.failed = 0    # whose picture could not be written


def _picture_names(g):
    """a cartridge's own names (ngt_picture_names() without clones): its set,
    the table's name and its Darksoft folders"""
    from . import tables
    out = []

    def add(n):
        n = n[:15]
        if not any(_low(x) == _low(n) for x in out) and len(out) < 16:
            out.append(n)
    add(g.set)
    if 0 <= g.id < len(tables.GAMES):
        add(tables.GAMES[g.id][0])
        for folder, game in tables.ALIASES:
            if game == g.id:
                add(folder)
    return out


# each kind of picture's folder in images/ (online.TITLE, INGAME, BOXART)
KIND_FOLDERS = ('128', 'ingame', 'boxart')


def _picture_rel(name, kind):
    low = ''.join(chr(ord(c) + 32) if 'A' <= c <= 'Z' else c for c in name)
    return 'images/%s/%s/%s.555' % (KIND_FOLDERS[kind], low[:1], low)


def _online_line(s):
    m = re.match(r'([0-9a-fA-F]{8}) ([a-z]+) (.+)', s)
    if not m:
        return None
    from . import online
    if m.group(2) not in online.KIND_KEYS:
        return None
    return [_cut(m.group(3)), int(m.group(1), 16), online.KIND_KEYS.index(m.group(2))]


def _write_online(d, records):
    from . import online
    lines = ['# ngoTool: the pictures it wrote from libretro-thumbnails (github.com/libretro-thumbnails),\n'
             '# their CRCs and kinds (the next run may replace them; the standard set keeps them)\n']
    lines += ['%08x %s %s\n' % (r[1], online.KIND_KEYS[r[2]], r[0]) for r in records]
    path = _find_ci(d, 'online.txt')
    try:
        os.makedirs(os.path.dirname(path), exist_ok=True)
    except OSError:
        return False
    return _write_whole(path, ''.join(lines).encode('utf-8', 'surrogateescape'))


def online_update(root, in_folder, kind, all_, log, progress=None):
    """ngt_pictures_online(): every game of the card at root (in_folder: root
    holds the copies and the discs itself) gets kind's picture from
    libretro-thumbnails where it has one, in kind's folder, under each of
    the game's own names: a game without a picture of that kind; with all_,
    every game, whatever picture of that kind it has. progress(done, total)
    before each game returns True to stop. (status, report, error): 0 done,
    1 stopped, -1 failed (on the first picture that could not be fetched)."""
    from . import discs, job, online
    rep = OnlineReport()
    say = log or (lambda line: None)
    if not 0 <= kind < online.KINDS:
        return -1, rep, 'no such kind of picture'
    st = plat.stat(root)
    if st is None or not st.dir:
        return -1, rep, '%s: no such folder' % root
    if in_folder:
        games_dir = discs_dir = root
    else:
        roms = _find_ci(root, 'roms')
        games_dir, discs_dir = _find_ci(roms, 'neogeo'), _find_ci(roms, 'neogeocd')
    games = []
    st = plat.stat(games_dir)
    if st is not None and st.dir:
        games = job.gather([games_dir])
    found = []
    st = plat.stat(discs_dir)
    if st is not None and st.dir:
        discs.scan(discs_dir, found)

    # each game's pictures: a cartridge's under each of its own names, a disc's (one the board
    # lists: a sheet loose or in a folder, not a zip) under its sheet's name
    items, entries = [], []  # items: (name, disc); entries: [set, rel, item, path, action]
    for g in games:
        for n in _picture_names(g):
            rel = _picture_rel(n, kind)
            if _safe_rel(rel):
                entries.append([0, rel, len(items), '', 0])
        items.append((g.set, False))
    for d in found:
        if d.form == discs.ZIP:
            continue
        first = d.name.encode('utf-8', 'surrogateescape')[:1]
        c = chr(first[0] + 32) if first and 65 <= first[0] <= 90 else first.decode('latin-1')
        rel = 'images/%s/%s/%s.555' % (KIND_FOLDERS[kind], c, d.name)
        if first and first[0] < 128 and _safe_rel(rel, True):
            entries.append([DISC_SET, rel, len(items), '', 0])
        items.append((d.name, True))
    rep.games = len(items)

    # what each file is
    dirs, online_recs, changed = [], [], [False] * len(SETS)
    for s in range(len(SETS)):
        d = _set_dir(root, s)
        dirs.append(d)
        recs = [r for r in map(_online_line, _read_lines(_find_ci(d, 'online.txt'))) if r]
        online_recs.append(recs)
        mine = [e for e in entries if e[0] == s]
        for e, path in zip(mine, _place(d, [e[1] for e in mine])):
            e[3] = path
            e[4] = _O_WRITE if all_ or plat.stat(path) is None else _O_HAS

    # room for those there are
    room = _Room(root)
    for e in sorted(entries, key=lambda e: (e[0], e[1].encode('utf-8', 'surrogateescape'))):
        label, is_disc = items[e[2]]
        if e[4] == _O_WRITE and (online.disc(label, kind) if is_disc else online.name(label, kind)) is not None:
            room.add(e[3], online.PIC_FILE)
    for s in range(len(SETS)):
        size = sum(len(e[1].encode('utf-8', 'surrogateescape')) + 20 for e in entries if e[0] == s)
        if size:
            room.add_records(size)
    if room.short():
        return -1, rep, room.short()

    status, err, cache = 0, '', {}
    for k, (label, is_disc) in enumerate(items):
        if progress and progress(k, len(items)):
            status = 1
            break
        mine_ = [e for e in entries if e[2] == k]
        write = [e for e in mine_ if e[4] == _O_WRITE]
        if not write:
            rep.kept += 1
            continue
        src = online.disc(label, kind) if is_disc else online.name(label, kind)
        key = (is_disc, src)
        if src is not None and key not in cache:
            try:
                pic = (online.get_disc if is_disc else online.get)(label, kind, _fetch_for_online)
            except online.Error as e:
                status, err = -1, '%s: %s' % (label, e)
                break
            cache[key] = online.pic_file(pic) if pic is not None else None
        data = cache.get(key) if src is not None else None
        if data is None:
            rep.none += 1
            say('%s: libretro-thumbnails has no %s of it' % (label, online.KIND_WORDS[kind]))
            continue
        crc = zlib.crc32(data)
        ok = True
        for e in write:
            try:
                os.makedirs(os.path.dirname(e[3]), exist_ok=True)
                written = _write_whole(e[3], data)
            except OSError:
                written = False
            if not written:
                say('%s: %s cannot be written' % (label, e[1]))
                ok = False
                continue
            r = _find_record(online_recs[e[0]], e[1])
            if r is None:
                r = [_cut(e[1]), crc, kind]
                online_recs[e[0]].append(r)
            r[1], r[2] = crc, kind
            changed[e[0]] = True
        if ok:
            rep.written += 1
            say('%s: %s written' % (label, online.KIND_WORDS[kind]))
        else:
            rep.failed += 1
    if status == 0 and progress:
        progress(len(items), len(items))
    for s in range(len(SETS)):
        if changed[s] and not _write_online(dirs[s], online_recs[s]) and status != -1:
            status, err = -1, 'online.txt, the record of the pictures written, cannot be written'
    return status, rep, err


def _fetch_for_online(url, limit, timeout):
    return _fetch(url, limit, timeout)
