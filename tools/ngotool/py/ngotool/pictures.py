"""ngoTool's standard pictures (ngt_pictures.h, ngt_pictures.c): the carousel
pictures released with pico-neogeo (NeoGeoMetadata.zip,
Metadata/neogeo/images/128/<c>/<set>.555) installed on the SD card, from the
newest release or a zip the user has.

The card's /metadata/neogeo keeps ngoTool's records (the board reads only
the pictures' own paths):
  release.txt    the release whose set is installed ("local": from a zip file)
  installed.txt  each standard file on the card and its CRC: the files the
                 next set may replace
  picked.txt     the pictures the user picked with ngoTool.exe (one path a line)
A file that is neither the standard one nor recorded as such - picked, or
made by the user - is kept, unless the user asks to replace those too. Each
file is written through a temporary name, the records last.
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

ASSET = 'NeoGeoMetadata.zip'
RELEASES_URL = 'https://api.github.com/repos/PicoPlus-devel/pico-neogeo/releases'
LOCAL_TAG = 'local'
USER_AGENT = 'ngoTool (pico-neogeo)'
ZIP_DIR = 'metadata/neogeo/'  # the set's folder in the zip, case ignored
MAX_ZIP = 64 << 20            # the set is 7 MB
MAX_LIST = 4 << 20
MAX_FILE = 4 << 20
MAX_FILES = 4096
REL_MAX = 160
LIST_TIMEOUT = 15
ZIP_TIMEOUT = 60
OWN = ('release.txt', 'installed.txt', 'picked.txt')
ADD, UPDATE, CURRENT, KEEP_PICKED, KEEP_MINE = range(5)
_TAG = re.compile(r'v([0-9]{1,9})\.([0-9]{1,9})(?:\.([0-9]{1,9}))?\Z')
_PART = re.compile(r'[A-Za-z0-9_.-]{1,64}\Z')
_DEVICE = re.compile(r'(con|prn|aux|nul|com[0-9]|lpt[0-9])\Z', re.I)


class Release:
    def __init__(self, tag, asset, url, size):
        self.tag, self.asset, self.url, self.size = tag, asset, url, size


class Report:
    def __init__(self):
        self.added = self.updated = self.current = self.kept = self.removed = self.left_out = 0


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


def _set_dir(card):
    """the card's /metadata/neogeo, there or not"""
    return _find_ci(_find_ci(card, 'Metadata'), 'neogeo')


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
    """what the card holds: the tag of its set ('' none) and the files its
    record lists"""
    d = _set_dir(card)
    return _read_tag(d), len(_installed(_find_ci(d, 'installed.txt')))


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

def _safe_rel(rel):
    """a path below Metadata/neogeo that may be written: parts of letters,
    digits, _ - and . (not first), no device name of Windows, 6 deep at most"""
    if len(rel.encode('utf-8', 'surrogateescape')) >= REL_MAX:
        return False
    parts = rel.split('/')
    if len(parts) > 6:
        return False
    for p in parts:
        if not _PART.match(p) or p[0] == '.' or _DEVICE.match(p.split('.', 1)[0]):
            return False
    return True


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
        inside = _low(name[:len(ZIP_DIR)]) == ZIP_DIR
        rel = name[len(ZIP_DIR):] if inside else name
        if not inside or any(_low(rel) == o for o in OWN):
            rep.left_out += 1
            continue
        if not _safe_rel(rel):
            return 'not a picture set: it holds a name not taken (%s)' % name, rep
        if (info.compress_type not in (0, 8) or info.flag_bits & 1 or info.file_size > MAX_FILE or
                len(entries) == MAX_FILES):
            return 'not a picture set: %s is packed in a way not read, or too large' % name, rep
        entries.append(dict(info=info, rel=rel, crc=info.CRC, size=info.file_size))
    if not entries:
        return 'not a picture set: the zip holds nothing in Metadata/neogeo/', rep
    entries.sort(key=lambda e: e['rel'].encode('utf-8', 'surrogateescape'))
    # what the card has
    d = _set_dir(card)
    installed = _installed(_find_ci(d, 'installed.txt'))
    picked = _picked(_find_ci(d, 'picked.txt'))
    for e, path in zip(entries, _place(d, [e['rel'] for e in entries])):
        e['path'] = path
    need = 64 * 1024
    picked_changed = False
    for e in entries:
        was, pick = _find_record(installed, e['rel']), _find_record(picked, e['rel'])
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
        else:
            e['action'] = KEEP_PICKED if pick else KEEP_MINE
        if pick and replace_mine and e['action'] == UPDATE:
            pick[1] = picked_changed = True  # the standard one from now on
        if e['action'] in (ADD, UPDATE):
            need += e['size']
    room = plat.free_space(card)
    if room is not None and room < need:
        return 'not enough free space (%u KB needed, %u KB free)' % (need >> 10, room >> 10), rep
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
    # the standard files the set no longer has, unchanged
    for rel, crc, seen in installed:
        if seen or not _safe_rel(rel) or _find_record(picked, rel):
            continue
        path = _place(d, [rel])[0]
        if _file_crc(path) == crc:
            try:
                os.remove(path)
            except OSError:
                continue
            log('removed, no longer in the set: %s' % rel)
            rep.removed += 1
    if not _write_records(d, entries, picked, picked_changed, tag):
        return '%s: its records cannot be written' % d, rep
    return None, rep


# --- The whole update -------------------------------------------------------------------

def update(card, zip_path, force, replace_mine, log, progress=None):
    """the whole update, its lines to log: from zip_path when given, else from
    the newest release unless the card has its set (force: every file checked
    anyway). 1: installed; 0: the card has the set; -1: failed (the reason
    logged)."""
    tag, files = card_state(card)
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
        if not force and tag == rel.tag:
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
        log('%d files of the zip left out (outside Metadata/neogeo/)' % rep.left_out)
    if err:
        log(err)
        return -1
    log('Pictures %s: %d added, %d updated, %d current, %d kept as yours, %d removed' % (
        source if source != LOCAL_TAG else 'from the zip file', rep.added, rep.updated, rep.current, rep.kept,
        rep.removed))
    return 1
