#!/usr/bin/env python3
"""Names .neo files the way the board finds their set: "<title> (<set>).neo".

    tools/neoname.py <in> <outdir> [--dry-run]

<in> is a folder of .neo files, or of zips that each hold one .neo file,
such as the Geolith pack's, whose files carry only the game's title
("Aero Fighters 2 ~ Sonic Wings 2.zip"). The board takes a .neo file's MAME
set from the last parentheses of its name (NeoSD's naming); without it the
game gets no protection chip, no title from MAME's list and no picture.

Each file's title is looked up among MAME's titles (tools/neo_titles.txt,
"/" written as "~", case, spaces and punctuation ignored), else in the table
of other titles below. A file whose header gives another year and a name
that shares no word with the set's titles holds another game and is left
out (the Geolith pack's "Shougi No Tatsujin - Master of Shougi" holds Metal
Slug 5's JAMMA PCB version); a year that differs alone is only noted. The file is copied (unpacked from its zip) to
<outdir> under the new name; a name that already ends in the set's
parentheses is kept. Names are cut at a word to at most 79 characters, the
longest the board takes. Files with no set found, another game in the
header, or a set already taken by another file are listed and not copied.
Nothing in <in> is changed.
"""
import argparse
import os
import re
import shutil
import struct
import sys
import zipfile

MAX_NAME = 79  # main.cpp: Game::neo holds the name and its terminator
TOOLS = os.path.dirname(os.path.abspath(__file__))

# Titles of the Geolith pack's files that are not MAME's, and their sets.
OTHER_TITLES = {
    'Bang Bang Busters (2010 NCI release)': 'b2b',
    'Battle Flip Shot': 'flipshot',
    'Chibi Marukochan Deluxe Quiz': 'marukodq',
    'Double Dragon': 'doubledr',
    'Fight Fever (set 1)': 'fightfev',
    'Fight Fever (set 2)': 'fightfeva',
    'Idol Mahjong Final Romance 2 (bootleg of CD version)': 'froman2b',
    'Pleasure Goal - 5 on 5 Mini Soccer ~ Futsal - 5 on 5 Mini Soccer (NGM-219)': 'pgoal',
    'Puzzle Bobble 2 ~ Bust-A-Move Again': 'pbobbl2n',
    'Quiz Daisousa Sen - The Last Count Down (Korean release)': 'quizdaisk',
    'Quiz King of Fighters (Korean release)': 'quizkofk',
    'Super Bubble Pop': 'sbp',
    'Super Sidekicks 3 - The Next Glory ~ Tokuten Ou 3 - Eikou e no Michi': 'ssideki3',
    'Syougi No Tatsujin - Master of Shougi': 'moshougi',
    'The King of Fighters 2003 (NGM-2710)': 'kof2003',
}


def norm(t):
    return re.sub(r'[^a-z0-9]', '', t.replace('/', '~').lower())


def words(t):
    return {w for w in re.findall(r'[a-z0-9]+', t.lower()) if len(w) >= 3}


def read_titles(path):
    """{normalised title: [set]}, {set: year}, {set: the words of its titles}"""
    titles, years, sets = {}, {}, {}
    for line in open(path, encoding='utf-8'):
        if line.startswith('#') or not line.strip():
            continue
        w = line.rstrip('\n').split('\t')
        years[w[0]] = w[1]
        sets[w[0]] = set().union(*(words(t) for t in w[2:]))
        for t in w[2:]:
            titles.setdefault(norm(t), [])
            if w[0] not in titles[norm(t)]:
                titles[norm(t)].append(w[0])
    return titles, years, sets


def neo_header(data):
    """(year, name) of a cartridge's .neo header, None if it is not one"""
    if len(data) < 128 or data[:3] != b'NEO' or data[3] != 1:
        return None
    p = struct.unpack_from('<I', data, 4)[0]
    year = struct.unpack_from('<I', data, 0x1c)[0]
    name = data[0x2c:0x4d].split(b'\0')[0].decode('latin-1').strip()
    return (year, name) if p else None  # a Neo Geo CD's .neo has no program


def sources(path):
    """[(title, open-function)] of the .neo files in path and in its zips"""
    out = []
    for f in sorted(os.listdir(path)):
        full = os.path.join(path, f)
        stem, ext = os.path.splitext(f)
        if ext.lower() == '.neo':
            out.append((stem, lambda full=full: open(full, 'rb'), f))
        elif ext.lower() == '.zip':
            with zipfile.ZipFile(full) as z:
                neos = [e for e in z.namelist() if e.lower().endswith('.neo')]
            if len(neos) == 1:
                out.append((stem, lambda full=full, e=neos[0]: zipfile.ZipFile(full).open(e), f))
            elif neos:
                print('%s: %d .neo files in it, left out' % (f, len(neos)))
    return out


def new_name(title, s):
    title = re.sub(r'\s*\(%s\)$' % re.escape(s), '', title, flags=re.I)
    tail = ' (%s).neo' % s
    if len(title) + len(tail) > MAX_NAME:
        cut = title[:MAX_NAME - len(tail)]
        title = cut[:cut.rfind(' ')] if ' ' in cut else cut
        title = title.rstrip(' -~,.(')
    return title + tail


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--titles', default=os.path.join(TOOLS, 'neo_titles.txt'))
    ap.add_argument('--dry-run', action='store_true')
    a = ap.parse_args()

    titles, years, set_words = read_titles(a.titles)
    other = {norm(t): s for t, s in OTHER_TITLES.items()}
    taken, problems, notes, done = {}, [], [], 0
    if not a.dry_run:
        os.makedirs(a.out, exist_ok=True)
    for title, opener, fname in sources(a.src):
        with opener() as f:
            hdr = neo_header(f.read(128))
        if not hdr:
            problems.append('%s: not a cartridge .neo file' % fname)
            continue
        m = re.search(r'\(([a-z0-9_]+)\)$', title)
        if m and m.group(1) in years:
            s = m.group(1)
        else:
            cands = titles.get(norm(title), [])
            s = cands[0] if len(cands) == 1 else other.get(norm(title))
            if not s:
                problems.append('%s: no MAME set has this title%s' % (
                    fname, ' (%s)' % ', '.join(cands) if cands else ''))
                continue
        other_year = hdr[0] and years.get(s, '0') != '0' and str(hdr[0]) != years[s]
        if other_year and hdr[1] and not words(hdr[1]) & (set_words.get(s, set()) | words(title)):
            problems.append('%s: its header names another game, "%s" %d (not %s)' % (fname, hdr[1], hdr[0], s))
            continue
        if other_year:
            notes.append('%s: the header says %d, MAME %s for %s' % (fname, hdr[0], years[s], s))
        if s in taken:
            problems.append('%s: the set %s is %s already' % (fname, s, taken[s]))
            continue
        name = new_name(title, s)
        taken[s] = fname
        print('%-10s %s' % (s, name))
        if not a.dry_run:
            with opener() as src, open(os.path.join(a.out, name), 'wb') as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
        done += 1
    for n in notes:
        print('note: ' + n)
    for p in problems:
        print('NOT COPIED ' + p)
    print('%d files named%s, %d not' % (done, ' (dry run)' if a.dry_run else ' in ' + a.out, len(problems)))
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
