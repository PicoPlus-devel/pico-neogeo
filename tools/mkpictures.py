#!/usr/bin/env python3
"""Makes the game carousel's pictures from your own ROMs.

    tools/mkpictures.py <romroot> <bios> <outdir> [--host hosttest/ng_host_o2]
                        [--picks tools/pictures.txt] [--sheet review.ppm] [--jobs N]

<romroot> holds the Darksoft folders, NeoSD .neo files (the set's name in
parentheses at the end of the file's name, see tools/neoname.py) or MAME
zips, <bios> is the UniBIOS the frames in --picks were chosen with
(uni-bios-40.zip). For each game that is there
the host harness runs it to its frame, and the picture is that frame's
304x224 window (x 8-311, as an MVS monitor shows it) shrunk to 128x96 by area
averaging. Folders without a frame, missing or failing, get no picture: the
board draws its placeholder for those. The ROMs stay with you. The
pictures released with the emulator, metadata/NeoGeoMetadata.zip, were made
this way, with tools/pictures.txt.

The pictures go where pico_shared's emulators keep their artwork (menu.cpp,
ARTWORKFILE), one file a game: <outdir>/images/128/<c>/<set>.555, <c> the
set's first character; copy <outdir> to /metadata/neogeo on the SD card.
A file is the width and the height (uint16 each), then width x height
pixels, RGB555 (0RRRRRGGGGGBBBBB), all little endian. A Darksoft folder that
MAME names differently gets its picture under both names, so a .neo file of
the game finds it too, and a clone in MAME's list without a picture of its
own gets its parent's, so every set of the list that a picture was made for
the parent of has one, whichever form of it is on the card.

--sheet writes every picture with its folder name to one PPM, to check them.

    tools/mkpictures.py --cd <discroot> <cdbios> <outdir> [--picks tools/pictures_cd.txt]
makes the Neo Geo CD discs' pictures in the same way: <discroot> holds the
discs as the board's /roms/neogeocd does (a .cue sheet there, or one in each
of its folders), <cdbios> is the CD BIOS the frames were chosen with
(uni-bioscd-33.zip). A disc's picture is <outdir>/images/128/<c>/<sheet>.555,
<sheet> its .cue sheet's name without ".cue" (Redump's), which the board
looks for it by; <c> that name's first character in lower case. A disc
Redump has renamed since (tools/cd_names.txt) gets its picture under both
names. Copy <outdir> to /metadata/neogeocd on the SD card: the discs have a
folder of their own, as their names hold spaces and brackets, which ngoTool
v0.1.2 does not take in /metadata/neogeo.
"""
import argparse
import concurrent.futures
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

W, H = 128, 96
X0, X1 = 8, 312            # the frame's columns that are shown, 304 of 320
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')


def read_picks(path):
    """[(folder, frame)] and {folder: the folder whose picture it shares}"""
    picks, same = [], {}
    for line in open(path):
        w = line.split('#')[0].split()
        if len(w) < 2 or w[1] == '-':
            continue
        if w[1].startswith('='):
            same[w[0].lower()] = w[1][1:].lower()
        else:
            picks.append((w[0], int(w[1])))
    return picks, same


def read_cd_picks(path):
    """[(sheet name, frame, more of the harness's options)]"""
    picks = []
    for line in open(path, encoding='utf-8'):
        line = line.rstrip('\n')
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        more = []
        if ' -- ' in line:
            line, rest = line.split(' -- ', 1)
            more = rest.split()
        frame, name = line.strip().split(' ', 1)
        picks.append((name.strip(), int(frame), more))
    return picks


def cd_discs(root):
    """sheet name -> its .cue sheet: in root, or the first in each of its folders, as the board finds them"""
    out = {}
    for f in sorted(os.listdir(root)):
        p = os.path.join(root, f)
        if os.path.isdir(p):
            cues = sorted(x for x in os.listdir(p) if x.lower().endswith('.cue'))
            if cues:
                out.setdefault(cues[0][:-4], os.path.join(p, cues[0]))
        elif f.lower().endswith('.cue'):
            out.setdefault(f[:-4], p)
    return out


def render_cd(host, cue, bios, name, frame, more):
    tmp = tempfile.mkdtemp(prefix='mkpictures_')
    try:
        cmd = [host, 'cd', str(frame + 1), '--cd-bios', bios, '--disc', cue,
               '--no-sound', '--dump', str(frame), '--out', tmp] + more
        r = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=1800)
        ppm = os.path.join(tmp, 'frame_%05d.ppm' % frame)
        if r.returncode or not os.path.exists(ppm):
            return name, None, (r.stderr.decode(errors='replace').strip().splitlines() or ['no frame'])[-1]
        return name, shrink(*read_ppm(ppm)), None
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def write_pictures(out, pictures):
    for name, pix in sorted(pictures.items()):
        d = os.path.join(out, 'images', str(W), name[0].lower())
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name + '.555'), 'wb') as f:
            f.write(struct.pack('<2H', W, H) +
                    b''.join(struct.pack('<H', (r << 10) | (g << 5) | b) for r, g, b in pix))


def cd_names():
    """[(a disc's older Redump name, its name now)], tools/cd_names.txt"""
    out = []
    for line in open(os.path.join(ROOT, 'tools', 'cd_names.txt'), encoding='utf-8'):
        line = line.rstrip('\n')
        if line and not line.startswith('#'):
            out.append(tuple(line.split('\t')))
    return out


def main_cd(a):
    discs = cd_discs(a.romroot)
    picks = [(discs[n], n, f, m) for n, f, m in read_cd_picks(a.picks or os.path.join(ROOT, 'tools', 'pictures_cd.txt'))
             if n in discs]
    done = {}
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for name, pix, err in ex.map(lambda p: render_cd(a.host, p[0], a.bios, p[1], p[2], p[3]), picks):
            if pix is None:
                print('%s: no picture: %s' % (name, err), file=sys.stderr)
            else:
                done[name] = pix
    made = len(done)
    for old, now in cd_names():  # the picture under the disc's other Redump name too
        if old.casefold() == now.casefold():
            continue  # one file on the card's FAT, which the board looks up ignoring case
        if old in done and now not in done:
            done[now] = done[old]
        elif now in done and old not in done:
            done[old] = done[now]
    write_pictures(a.out, done)
    print('%s: %d pictures of %d discs, %d files with the other Redump names' % (
        os.path.join(a.out, 'images', str(W)), made, len(discs), len(done)))
    if a.sheet:
        write_sheet(a.sheet, sorted((n, p) for n, p in done.items() if n in discs))
        print('sheet:', a.sheet)


def mame_names():
    """folder -> MAME set name, for the Darksoft folders named differently;
    set -> its parent's name, for the clones"""
    src = open(os.path.join(ROOT, 'neogeo', 'ng_games.h')).read()
    body = src[src.index('ng_games[NG_GAME_COUNT] = {'):]
    games = re.findall(r'^\s*\{"([^"]+)", "(?:[^"\\]|\\.)*", "(?:[^"\\]|\\.)*", \d+, (-?\d+),',
                       body[:body.index('};')], re.M)
    names = [n for n, _ in games]
    alias = re.findall(r'\{"([^"]+)", (\d+)\}', src[src.index('ng_game_aliases['):])
    parent = {n.lower(): names[int(p)].lower() for n, p in games if int(p) >= 0}
    return {f.lower(): names[int(i)].lower() for f, i in alias}, parent


def read_ppm(path):
    d = open(path, 'rb').read()
    head = d.split(maxsplit=3)
    w, h = int(head[1]), int(head[2])
    return w, h, d[len(d) - w * h * 3:]


def weights(n_src, n_dst):
    """per destination pixel: (source index, share) pairs summing to 1"""
    s = n_src / n_dst
    out = []
    for i in range(n_dst):
        a, b = i * s, (i + 1) * s
        ws = []
        j = int(a)
        while j < b - 1e-9:
            lo, hi = max(a, j), min(b, j + 1)
            ws.append((j, (hi - lo) / s))
            j += 1
        out.append(ws)
    return out


def shrink(w, h, rgb):
    wx = weights(X1 - X0, W)
    wy = weights(h, H)
    pix = []
    for ys in wy:
        for xs in wx:
            acc = [0.0, 0.0, 0.0]
            for y, fy in ys:
                row = y * w
                for x, fx in xs:
                    o = (row + X0 + x) * 3
                    f = fy * fx
                    acc[0] += rgb[o] * f
                    acc[1] += rgb[o + 1] * f
                    acc[2] += rgb[o + 2] * f
            pix.append(tuple(min(31, int(c * 31 / 255 + 0.5)) for c in acc))
    return pix


def neo_files(romroot):
    """set name -> its .neo file, as the board names them, else its MAME zip"""
    out = {}
    for f in sorted(os.listdir(romroot)):
        if f.lower().endswith('.neo'):
            m = re.search(r'\(([^()]+)\)\.neo$', f, re.I)
            out.setdefault((m.group(1) if m else f[:-4]).lower(), os.path.join(romroot, f))
    for f in sorted(os.listdir(romroot)):
        if f.lower().endswith('.zip') and f.lower() != 'neogeo.zip' and 'bios' not in f.lower():
            out.setdefault(f[:-4].lower(), os.path.join(romroot, f))
    return out


def render(host, path, bios, folder, frame):
    tmp = tempfile.mkdtemp(prefix='mkpictures_')
    try:
        cmd = [host, path, str(frame + 1), '--bios', bios,
               '--no-sound', '--dump', str(frame), '--out', tmp]
        r = subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=900)
        ppm = os.path.join(tmp, 'frame_%05d.ppm' % frame)
        if r.returncode or not os.path.exists(ppm):
            return folder, None, (r.stderr.decode(errors='replace').strip().splitlines() or ['no frame'])[-1]
        return folder, shrink(*read_ppm(ppm)), None
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def write_sheet(path, pics):
    """the pictures in rows of 8, each with its folder name under it"""
    font = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})',
                                           open(os.path.join(ROOT, 'pico_shared', 'font_8x8.h')).read())]
    cols, cw, ch = 8, W + 8, H + 16
    rows = (len(pics) + cols - 1) // cols
    sw, sh = cols * cw, rows * ch
    img = bytearray([40]) * (sw * sh * 3)
    for k, (name, pix) in enumerate(pics):
        x0, y0 = (k % cols) * cw + 4, (k // cols) * ch + 2
        for i, (r, g, b) in enumerate(pix):
            o = ((y0 + i // W) * sw + x0 + i % W) * 3
            img[o:o + 3] = bytes((r * 255 // 31, g * 255 // 31, b * 255 // 31))
        for n, c in enumerate(name[:16]):
            for r in range(8):
                bits = font[r * 95 + ord(c) - 0x20] if 0x20 <= ord(c) < 0x7f else 0
                for b in range(8):
                    if bits >> b & 1:
                        o = ((y0 + H + 4 + r) * sw + x0 + n * 8 + b) * 3
                        img[o:o + 3] = b'\xff\xff\xff'
    with open(path, 'wb') as f:
        f.write(b'P6\n%d %d\n255\n' % (sw, sh) + bytes(img))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('romroot')
    ap.add_argument('bios')
    ap.add_argument('out')
    ap.add_argument('--host', default=os.path.join(ROOT, 'hosttest', 'ng_host_o2'))
    ap.add_argument('--picks')
    ap.add_argument('--sheet')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--cd', action='store_true', help='Neo Geo CD discs (see above)')
    a = ap.parse_args()
    if a.cd:
        main_cd(a)
        return
    a.picks = a.picks or os.path.join(ROOT, 'tools', 'pictures.txt')

    picks, same = read_picks(a.picks)
    (mame, parent), neo = mame_names(), neo_files(a.romroot)

    def source(folder):
        """the game's Darksoft folder, else its .neo file or MAME zip, else None"""
        if os.path.isdir(os.path.join(a.romroot, folder)):
            return os.path.join(a.romroot, folder)
        return neo.get(folder.lower()) or neo.get(mame.get(folder.lower(), ''))

    picks = [(source(f), f, n) for f, n in picks if source(f)]
    done = {}
    with concurrent.futures.ThreadPoolExecutor(a.jobs) as ex:
        for folder, pix, err in ex.map(lambda p: render(a.host, p[0], a.bios, p[1], p[2]), picks):
            if pix is None:
                print('%-12s no picture: %s' % (folder, err), file=sys.stderr)
            else:
                done[folder.lower()] = pix
    order = sorted(done)
    pictures = {f: done[f] for f in order}
    for folder, other in same.items():
        if other in done and source(folder):
            pictures[folder] = done[other]
    for folder, name in mame.items():
        if folder in pictures and name not in pictures:
            pictures[name] = pictures[folder]
    for name, p in sorted(parent.items()):
        if name not in pictures and p in pictures:
            pictures[name] = pictures[p]
    for name, pix in sorted(pictures.items()):
        d = os.path.join(a.out, 'images', str(W), name[0])
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name + '.555'), 'wb') as f:
            f.write(struct.pack('<2H', W, H) +
                    b''.join(struct.pack('<H', (r << 10) | (g << 5) | b) for r, g, b in pix))
    print('%s: %d pictures, %d files' % (os.path.join(a.out, 'images', str(W)), len(order), len(pictures)))
    if a.sheet:
        write_sheet(a.sheet, [(f, done[f]) for f in order])
        print('sheet:', a.sheet)


if __name__ == '__main__':
    main()
