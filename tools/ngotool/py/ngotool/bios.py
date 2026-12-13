"""The BIOS files picoNeoGeo needs on the SD card (ngt_picker.h,
ngt_bios_*()), all 128 KB, downloaded as updateAll installs them
(pico-bootLoader updateAll.json: bios_neogeo_unibios, _sfix and _sm1) into
the card's /bios:
  uni-bios.rom  the Universe BIOS 4.0 (every game), in the zip from its
                author's site
  sfix.sfix     the MVS's fix layer ROM (arcade mode)
  sm1.sm1       the MVS's sound program (arcade mode)
The environment's NGT_UNIBIOS, NGT_SFIX and NGT_SM1 give other addresses or
files (tests).
"""
import io
import os
import zipfile
import zlib

from . import plat
from .mame import _low
from .pictures import _Error, _fetch, _find_ci, _read_all, _write_whole

SIZE = 0x20000
MAX_ZIP = 16 << 20
TIMEOUT = 30
COPYRIGHT = ('BIOS files are copyright of their manufacturers and are not part of this project. Holding the rights '
             'to them is your responsibility.')
UNI, SFIX, SM1 = range(3)
# name, site, environment, url, the file in the download (a zip; None: the download is the file), CRC
FILES = (
    ('uni-bios.rom', 'unibios.free.fr', 'NGT_UNIBIOS', 'http://unibios.free.fr/download/uni-bios-40.zip',
     'uni-bios.rom', 0xa7aab458),
    ('sfix.sfix', 'archive.org', 'NGT_SFIX', 'https://archive.org/download/mister_bios_db/NeoGeo.zip/sfix.sfix',
     None, 0xc2ea0cfd),
    ('sm1.sm1', 'github.com', 'NGT_SM1',
     'https://raw.githubusercontent.com/Abdess/retrobios/e9ef630b3afde71523b56c902bc79efda3abf4b4/bios/SNK/'
     'Neo%20Geo/sm1.sm1', None, 0x94416d67),
)


def name(i):
    return FILES[i][0]


def site(i):
    return FILES[i][1]


def _zip(path):
    """the zip at path, None: not one"""
    data = _read_all(path, MAX_ZIP)
    if data is None:
        return None
    try:
        return zipfile.ZipFile(io.BytesIO(data))
    except (zipfile.BadZipFile, ValueError):
        return None


def _member(z, info):
    """the member's bytes, None: not readable (its CRC included)"""
    if info.file_size != SIZE or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
        return None
    try:
        return z.read(info)
    except (zipfile.BadZipFile, ValueError, OSError, zlib.error):
        return None


def _uni_in(d, shared):
    """the UniBIOS in folder d as the board looks for it (main.cpp
    uniBiosFrom()): uni-bios.rom, else a zip whose name holds "bios"
    (shared: "uni" and "bios") with a .rom of 128 KB"""
    names = plat.listdir(d) or ()
    for n in names:
        if _low(n) == 'uni-bios.rom':
            st = plat.stat(os.path.join(d, n))
            if st is not None and not st.dir and st.size == SIZE:
                return True
    for n in names:
        low = _low(n)
        if not low.endswith('.zip') or 'bios' not in low or (shared and 'uni' not in low):
            continue
        z = _zip(os.path.join(d, n))
        if z is None:
            continue
        with z:
            for info in z.infolist():
                if _low(info.filename).endswith('.rom') and _member(z, info) is not None:
                    return True
    return False


def _mvs_in(d, file_name):
    """an MVS file in folder d: loose, or in MAME's neogeo.zip (main.cpp
    mvsFile())"""
    st = plat.stat(_find_ci(d, file_name))
    if st is not None and not st.dir and st.size == SIZE:
        return True
    path = _find_ci(d, 'neogeo.zip')
    st = plat.stat(path)
    z = _zip(path) if st is not None and not st.dir else None
    if z is None:
        return False
    with z:
        low = _low(file_name)
        return any(_low(info.filename) == low and info.file_size == SIZE and
                   info.compress_type in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED) for info in z.infolist())


def missing(card):
    """the files the card lacks (their indexes), where the board looks for
    them: /bios, then /roms/neogeo"""
    bios_dir = _find_ci(card, 'bios')
    neogeo = _find_ci(_find_ci(card, 'roms'), 'neogeo')
    out = []
    if not _uni_in(bios_dir, True) and not _uni_in(neogeo, False):
        out.append(UNI)
    for i in (SFIX, SM1):
        if not _mvs_in(bios_dir, name(i)) and not _mvs_in(neogeo, name(i)):
            out.append(i)
    return out


def download(card, i, progress=None):
    """file i downloaded, its CRC checked, written to bios/<name> on the card:
    its path. _Error(text, status): not."""
    file_name, _, env, url, member, crc = FILES[i]
    url = os.environ.get(env) or url
    try:
        got = _fetch(url, MAX_ZIP, TIMEOUT, progress)
    except _Error as e:
        raise _Error('%s: %s' % (url, e.args[0]), e.args[1])
    data = None
    found = False
    if member is None:
        found = len(got) == SIZE
        data = got if found else None
    else:
        try:
            with zipfile.ZipFile(io.BytesIO(got)) as z:
                low = _low(member)
                for info in z.infolist():
                    if _low(info.filename) == low and info.file_size == SIZE:
                        found = True
                        data = _member(z, info)
                        break
        except (zipfile.BadZipFile, ValueError):
            pass
    if data is None or zlib.crc32(data) != crc:
        if not found and member is not None:
            why = 'no %s of 128 KB in it' % member
        elif not found:
            why = 'not a file of 128 KB'
        else:
            why = 'not the %s expected' % file_name
        raise _Error('%s: %s' % (url, why), 0)
    bios_dir = _find_ci(card, 'bios')
    path = _find_ci(bios_dir, file_name)
    if not plat.mkdirs(bios_dir) or not _write_whole(path, data):
        raise _Error('%s cannot be written' % path, 0)
    return path
