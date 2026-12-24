"""The BIOS files picoNeoGeo needs on the SD card (ngt_picker.h,
ngt_bios_*()), downloaded as updateAll installs them (pico-bootLoader
updateAll.json: bios_neogeo_unibios, _sfix, _sm1 and _unibioscd) into the
card's /bios:
  uni-bios.rom    the Universe BIOS 4.0 (every game), in the zip from its
                  author's site
  sfix.sfix       the MVS's fix layer ROM (arcade mode)
  sm1.sm1         the MVS's sound program (arcade mode)
  uni-bioscd.rom  the Universe BIOS CD 3.3 (Neo Geo CD discs), in the zip
                  from its author's site; 512 KB, the others 128 KB
The environment's NGT_UNIBIOS, NGT_SFIX, NGT_SM1 and NGT_UNIBIOSCD give other
addresses or files (tests).
"""
import io
import os
import zipfile
import zlib

from . import plat
from .mame import _low
from .pictures import _Error, _fetch, _find_ci, _read_all, _write_whole

SIZE = 0x20000
CD_SIZE = 0x80000
MAX_ZIP = 16 << 20
TIMEOUT = 30
COPYRIGHT = ('BIOS files are copyright of their manufacturers and are not part of this project. Holding the rights '
             'to them is your responsibility.')
UNI, SFIX, SM1, CD = range(4)
# name, site, environment, url, the file in the download (a zip; None: the download is the file), CRC, size
FILES = (
    ('uni-bios.rom', 'unibios.free.fr', 'NGT_UNIBIOS', 'http://unibios.free.fr/download/uni-bios-40.zip',
     'uni-bios.rom', 0xa7aab458, SIZE),
    ('sfix.sfix', 'archive.org', 'NGT_SFIX', 'https://archive.org/download/mister_bios_db/NeoGeo.zip/sfix.sfix',
     None, 0xc2ea0cfd, SIZE),
    ('sm1.sm1', 'github.com', 'NGT_SM1',
     'https://raw.githubusercontent.com/Abdess/retrobios/e9ef630b3afde71523b56c902bc79efda3abf4b4/bios/SNK/'
     'Neo%20Geo/sm1.sm1', None, 0x94416d67, SIZE),
    ('uni-bioscd.rom', 'unibios.free.fr', 'NGT_UNIBIOSCD', 'http://unibios.free.fr/download/uni-bioscd-33.zip',
     'uni-bioscd.rom', 0xff3abc59, CD_SIZE),
)
# the Neo Geo CD BIOSes the board takes (main.cpp cdBiosNames): a file, or a
# prefix when it ends in '*' (then a .zip), and the member of a zip
CD_NAMES = (('uni-bioscd.rom', None), ('uni-bioscd*', 'uni-bioscd.rom'), ('neocd.bin', None),
            ('neocdz.zip', 'neocd.bin'), ('top-sp1.bin', None), ('front-sp1.bin', None),
            ('neocd.zip', 'top-sp1.bin'), ('neocd.zip', 'front-sp1.bin'))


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


def _member(z, info, size=SIZE):
    """the member's bytes, None: not readable (its CRC included)"""
    if info.file_size != size or info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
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


def _cd_in(d):
    """a Neo Geo CD BIOS in folder d, as the board looks for one (main.cpp
    cdBiosFind()): a file of 512 KB, or the member of a zip"""
    names = plat.listdir(d) or ()
    for file_name, member in CD_NAMES:
        star = file_name.endswith('*')
        for n in names:
            low = _low(n)
            if not (low.startswith(file_name[:-1]) and low.endswith('.zip') if star else low == file_name):
                continue
            path = os.path.join(d, n)
            st = plat.stat(path)
            if st is None or st.dir:
                continue
            if member is None:
                if st.size == CD_SIZE:
                    return True
                continue
            z = _zip(path)
            if z is None:
                continue
            with z:
                if any(_low(info.filename) == member and info.file_size == CD_SIZE and
                       info.compress_type in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED) for info in z.infolist()):
                    return True
    return False


def missing(card):
    """the files the card lacks (their indexes), where the board looks for
    them: /bios, then /roms/neogeo; the CD's only when the card has
    /roms/neogeocd, any CD BIOS the board takes in /bios or there"""
    bios_dir = _find_ci(card, 'bios')
    roms = _find_ci(card, 'roms')
    neogeo = _find_ci(roms, 'neogeo')
    out = []
    if not _uni_in(bios_dir, True) and not _uni_in(neogeo, False):
        out.append(UNI)
    for i in (SFIX, SM1):
        if not _mvs_in(bios_dir, name(i)) and not _mvs_in(neogeo, name(i)):
            out.append(i)
    cd = _find_ci(roms, 'neogeocd')
    st = plat.stat(cd)
    if st is not None and st.dir and not _cd_in(bios_dir) and not _cd_in(cd):
        out.append(CD)
    return out


def download(card, i, progress=None):
    """file i downloaded, its CRC checked, written to bios/<name> on the card:
    its path. _Error(text, status): not."""
    file_name, _, env, url, member, crc, size = FILES[i]
    url = os.environ.get(env) or url
    try:
        got = _fetch(url, MAX_ZIP, TIMEOUT, progress)
    except _Error as e:
        raise _Error('%s: %s' % (url, e.args[0]), e.args[1])
    data = None
    found = False
    if member is None:
        found = len(got) == size
        data = got if found else None
    else:
        try:
            with zipfile.ZipFile(io.BytesIO(got)) as z:
                low = _low(member)
                for info in z.infolist():
                    if _low(info.filename) == low and info.file_size == size:
                        found = True
                        data = _member(z, info, size)
                        break
        except (zipfile.BadZipFile, ValueError):
            pass
    if data is None or zlib.crc32(data) != crc:
        if not found and member is not None:
            why = 'no %s of %d KB in it' % (member, size >> 10)
        elif not found:
            why = 'not a file of %d KB' % (size >> 10)
        else:
            why = 'not the %s expected' % file_name
        raise _Error('%s: %s' % (url, why), 0)
    bios_dir = _find_ci(card, 'bios')
    path = _find_ci(bios_dir, file_name)
    if not plat.mkdirs(bios_dir) or not _write_whole(path, data):
        raise _Error('%s cannot be written' % path, 0)
    return path
