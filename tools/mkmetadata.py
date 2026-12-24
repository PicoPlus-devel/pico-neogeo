#!/usr/bin/env python3
"""Makes metadata/NeoGeoMetadata.zip: the carousel's pictures and the game
info of picoNeoGeo. Run by whoever makes a release, not by users.

    tools/mkmetadata.py <basedir> <zip> [--cache DIR] [--jobs N] [--sheets DIR]

<basedir> holds neogeo/ and neogeocd/ as tools/mkpictures.py and
tools/mkinfo.py make them: images/128/<c>/<name>.555, the title screens made
from the ROMs, and info.tsv.

The pictures come from libretro-thumbnails (github.com/libretro-thumbnails),
at the commits and by the names of ngoTool's table (tools/mkonline.py), made
into the carousel's as ngoTool's online pictures are (tools/ngotool/py/ngotool/
online.py). The zip holds, in Metadata/neogeo and Metadata/neogeocd:
  images/128/<c>/<name>.555     the title screens; <basedir>'s for a game
                                libretro-thumbnails has none of
  images/ingame/<c>/<name>.555  the game being played
  images/boxart/<c>/<name>.555  the box art
  info.tsv                      <basedir>'s
<name> is a set's name (a cartridge) or the name of a disc's .cue sheet, <c>
its first character in lower case. The title screens are there for every set
and for the Darksoft folders MAME names differently, as picoNeoGeo v0.1 looks
for them; an in-game picture or box art of a clone only when it is not its
parent's, which the board shows otherwise. A disc has its pictures under its
Redump name and under the older ones (tools/cd_names.txt).

Before the release of a new zip, run tools/mkreleased.py: ngoTool then knows
the pictures of the last release and brings them up to date.

--cache keeps the pictures fetched, for the next run. --sheets writes contact
sheets (PPM) of each kind, to check them by eye.
"""
import argparse
import concurrent.futures
import hashlib
import os
import sys
import time
import urllib.error
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, 'ngotool', 'py'))
import mkpictures  # noqa: E402
from ngotool import online, tables  # noqa: E402

FOLDER = ('128', 'ingame', 'boxart')  # by kind, in images/
STAMP = (2025, 1, 1, 0, 0, 0)


class NotFetched(Exception):
    pass


def fetcher(cache):
    """online.py's fetch(url, limit, timeout), kept in cache"""
    def fetch(url, limit, timeout):
        path = os.path.join(cache, hashlib.sha1(url.encode()).hexdigest()) if cache else None
        if path and os.path.exists(path):
            with open(path, 'rb') as f:
                return f.read()
        for attempt in range(4):
            try:
                req = urllib.request.Request(url, headers={'User-Agent': 'ngotool-mkmetadata'})
                with urllib.request.urlopen(req, timeout=timeout) as r:
                    data = r.read(limit + 1)
                break
            except urllib.error.HTTPError as e:
                raise NotFetched('HTTP %d' % e.code, e.code)
            except OSError as e:
                if attempt == 3:
                    raise NotFetched(str(e), 0)
                time.sleep(2 << attempt)
        if len(data) > limit:
            raise NotFetched('too large', 0)
        if path:
            with open(path + '.tmp%d' % os.getpid(), 'wb') as f:
                f.write(data)
            os.replace(path + '.tmp%d' % os.getpid(), path)
        return data
    return fetch


def picture(job):
    """(cd, name there, kind) -> the .555 file's bytes, None: not there"""
    cd, there, kind, cache = job
    env, repo = (('NGT_LIBRETRO_CD', online.CD_REPO + '/' + online.CD_COMMIT) if cd
                 else ('NGT_LIBRETRO', online.REPO + '/' + online.COMMIT))
    pic = online._get(env, repo, there, kind, fetcher(cache))
    return online.pic_file(pic) if pic else None


def base_pictures(d):
    """name -> file bytes of <basedir>/<d>/images/128"""
    out = {}
    root = os.path.join(d, 'images', '128')
    for sub in sorted(os.listdir(root)):
        for f in sorted(os.listdir(os.path.join(root, sub))):
            if f.endswith('.555'):
                with open(os.path.join(root, sub, f), 'rb') as h:
                    out[f[:-4]] = h.read()
    return out


def disc_names(base):
    """the discs: those with a picture or info, and their other Redump names"""
    names = set(base_pictures(os.path.join(base, 'neogeocd')))
    with open(os.path.join(base, 'neogeocd', 'info.tsv'), encoding='utf-8') as f:
        names |= {line.split('\t')[0] for line in f if not line.startswith('#')}
    for pair in mkpictures.cd_names():
        names |= set(pair)
    by_low = {}  # one file on the card's FAT, which the board looks up ignoring case
    for n in sorted(names, key=lambda n: n.encode('utf-8')):
        by_low.setdefault(n.casefold(), n)
    return sorted(by_low.values(), key=lambda n: n.encode('utf-8'))


def unpack(data):
    pix = []
    for i in range(4, len(data), 2):
        v = data[i] | data[i + 1] << 8
        pix.append((v >> 10 & 31, v >> 5 & 31, v & 31))
    return pix


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('base')
    ap.add_argument('zip')
    ap.add_argument('--cache')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--sheets')
    a = ap.parse_args()
    if a.cache:
        os.makedirs(a.cache, exist_ok=True)

    sets = [g[0] for g in tables.GAMES]
    parent = {g[0]: tables.GAMES[g[4]][0] for g in tables.GAMES if g[4] >= 0}
    discs = disc_names(a.base)
    want = {}  # (cd, name there, kind) -> its file
    for kind in range(online.KINDS):
        for s in sets:
            want[(False, online.name(s, kind), kind)] = None
        for d in discs:
            want[(True, online.disc(d, kind), kind)] = None
    jobs = [k for k in want if k[1]]
    print('%d pictures to fetch or make' % len(jobs), flush=True)
    with concurrent.futures.ProcessPoolExecutor(a.jobs) as ex:
        for n, (k, data) in enumerate(zip(jobs, ex.map(picture, [k + (a.cache,) for k in jobs], chunksize=4)), 1):
            if data is None:
                sys.exit('%s: libretro-thumbnails does not have it any more' % k[1])
            want[k] = data
            if n % 200 == 0:
                print('  %d' % n, flush=True)

    files = {}  # path in the zip -> bytes

    def put(which, kind, name, data):
        files['Metadata/%s/images/%s/%s/%s.555' % (which, FOLDER[kind], name[0].lower(), name)] = data

    # the cartridges: every set's title screen, and those of <basedir>'s other names
    base = base_pictures(os.path.join(a.base, 'neogeo'))
    low = {n.lower(): d for n, d in base.items()}
    alias = mkpictures.mame_names()[0]
    of = {s: {k: want.get((False, online.name(s, k), k)) for k in range(online.KINDS)} for s in sets}
    counts = []
    own = 0
    titles = {}
    for s in sets:
        d = of[s][online.TITLE] or low.get(s.lower())
        own += d is not None and of[s][online.TITLE] is None
        if d:
            titles[s] = d
    by_low = {s.lower(): s for s in sets}
    for n, d in base.items():
        if n.lower() not in by_low:
            s = by_low.get(alias.get(n.lower(), ''))
            titles[n] = titles.get(s, d) if s else d
    for n, d in titles.items():
        put('neogeo', online.TITLE, n, d)
    counts.append('%d title screens (%d of them from the ROMs)' % (len(titles), own))
    for kind in (online.INGAME, online.BOXART):
        n = 0
        for s in sets:
            d = of[s][kind]
            if d and not (s in parent and of[parent[s]][kind] == d):
                put('neogeo', kind, s, d)
                n += 1
        counts.append('%d %s' % (n, online.KIND_PLURAL[kind]))
    print('Neo Geo: ' + ', '.join(counts))

    # the discs, each under all its names
    base_cd = base_pictures(os.path.join(a.base, 'neogeocd'))
    low = {n.casefold(): d for n, d in base_cd.items()}
    counts = []
    for kind in range(online.KINDS):
        got = {d: want.get((True, online.disc(d, kind), kind)) for d in discs}
        own = 0
        if kind == online.TITLE:
            for d in discs:
                if got[d] is None and d.casefold() in low:
                    got[d] = low[d.casefold()]
                    own += 1
        by_low = {d.casefold(): d for d in discs}
        for old, now in mkpictures.cd_names():
            o, w = by_low[old.casefold()], by_low[now.casefold()]
            got[o], got[w] = got[o] or got[w], got[w] or got[o]
        for d, data in got.items():
            if data:
                put('neogeocd', kind, d, data)
        counts.append('%d %s' % (sum(1 for x in got.values() if x), online.KIND_PLURAL[kind]))
        if own:
            counts[-1] += ' (%d of them from the discs)' % own
    print('Neo Geo CD: ' + ', '.join(counts))

    for which in ('neogeo', 'neogeocd'):
        with open(os.path.join(a.base, which, 'info.tsv'), 'rb') as f:
            files['Metadata/%s/info.tsv' % which] = f.read()

    dirs = set()
    for p in files:
        parts = p.split('/')[:-1]
        dirs |= {'/'.join(parts[:i + 1]) + '/' for i in range(len(parts))}
    with zipfile.ZipFile(a.zip + '.tmp', 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for p in sorted(list(files) + list(dirs), key=lambda p: p.encode('utf-8')):
            i = zipfile.ZipInfo(p, STAMP)
            i.create_system = 3
            i.external_attr = (0o40755 << 16 | 0x10) if p.endswith('/') else 0o100644 << 16
            i.compress_type = zipfile.ZIP_STORED if p.endswith('/') else zipfile.ZIP_DEFLATED
            z.writestr(i, b'' if p.endswith('/') else files[p], compresslevel=9)
    os.replace(a.zip + '.tmp', a.zip)
    print('%s: %d files, %d bytes' % (a.zip, len(files), os.path.getsize(a.zip)))

    if a.sheets:
        os.makedirs(a.sheets, exist_ok=True)
        for which in ('neogeo', 'neogeocd'):
            for k in range(online.KINDS):
                at = 'Metadata/%s/images/%s/' % (which, FOLDER[k])
                pics = sorted((p.rsplit('/', 1)[1][:-4], unpack(d)) for p, d in files.items() if p.startswith(at))
                for part in range(0, len(pics), 80):
                    path = os.path.join(a.sheets, '%s_%s_%d.ppm' % (which, FOLDER[k], part // 80))
                    mkpictures.write_sheet(path, pics[part:part + 80])


if __name__ == '__main__':
    main()
