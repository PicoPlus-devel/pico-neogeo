#!/usr/bin/env python3
"""Makes ngoTool's tables of the pictures libretro-thumbnails has of each Neo
Geo game and Neo Geo CD disc (tools/ngotool/ngt_online_names.h and
tools/ngotool/py/ngotool/online_names.py), for "Get online pictures" in the
pick window and the online pictures of Install carousel pictures.

    tools/mkonline.py

libretro-thumbnails (github.com/libretro-thumbnails, "SNK - Neo Geo") has
three pictures of most games: the title screen (Named_Titles), a picture of
the game being played (Named_Snaps) and the box art (Named_Boxarts), each
named after the game as libretro-database's "SNK - Neo Geo.dat" names it,
with &*/:`<>?\\|" as "_". The dat gives each game's set by its .neo file.
A set of ngoTool's game table (tools/ngotool/py/ngotool/tables.py) gets the
names of its own pictures, else those tools/online_names.txt gives it, else
of its parent's (a kind that file says so: always), each kind for itself. "SNK - Neo Geo CD" names its pictures
after the discs, mostly as Redump names them; the table lists them all, with
the kinds each has, and the discs online_names.txt names. The tables pin each
repository's commit, so the files they name stay where they are.

Fetches from api.github.com and raw.githubusercontent.com (no account).
"""
import json
import os
import re
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'ngotool', 'py'))
from ngotool import tables  # noqa: E402

REPO = 'SNK_-_Neo_Geo'
CD_REPO = 'SNK_-_Neo_Geo_CD'
KINDS = ('Named_Titles', 'Named_Snaps', 'Named_Boxarts')
DAT = 'https://raw.githubusercontent.com/libretro/libretro-database/master/dat/SNK%20-%20Neo%20Geo.dat'
UA = {'User-Agent': 'ngotool-mkonline', 'Accept': 'application/vnd.github+json'}
OUT = os.path.join(HERE, 'ngotool', 'ngt_online_names.h')
OUT_PY = os.path.join(HERE, 'ngotool', 'py', 'ngotool', 'online_names.py')


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=60) as r:
        return r.read()


def c_str(s):
    if s is None:
        return 'NULL'
    out = []
    for b in s.encode('utf-8'):
        c = chr(b)
        out.append('\\' + c if c in '"\\' else c if 32 <= b < 127 and c != '?' else '\\%03o' % b)
    return '"' + ''.join(out) + '"'


def listing(repo):
    """the repository's head commit, and the names (without .png) of each kind's pictures"""
    sha = json.loads(get('https://api.github.com/repos/libretro-thumbnails/%s/commits/master' % repo))['sha']
    tree = json.loads(get('https://api.github.com/repos/libretro-thumbnails/%s/git/trees/%s?recursive=1' % (repo, sha)))
    if tree.get('truncated'):
        sys.exit('%s: the list of its files is cut short' % repo)
    have = {k: set() for k in KINDS}
    for e in tree['tree']:
        p = e['path']
        if e.get('type') == 'blob' and '/' in p and p.endswith('.png') and p.split('/')[0] in have:
            have[p.split('/')[0]].add(p.split('/', 1)[1][:-4])
    return sha, have


def unsafe(s):
    """s as libretro-thumbnails names a file"""
    return re.sub(r'[&*/:`<>?\\|"]', '_', s)


def read_also():
    """({set: name}, {disc: name}, {(set, kind)} to take from the parent) of tools/online_names.txt"""
    out = {'cart': {}, 'disc': {}}
    parents = set()
    with open(os.path.join(HERE, 'online_names.txt'), encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if line and not line.startswith('#'):
                kind, what, name = line.split('\t')
                if kind == 'parent':
                    parents.update((s, what) for s in name.split())
                else:
                    out[kind][what] = name
    return out['cart'], out['disc'], parents


def main():
    also, disc_also, parents = read_also()
    sha, have = listing(REPO)
    low = {k: {} for k in KINDS}  # the dat and the pictures do not always agree on upper and lower case
    for k in KINDS:
        for n in have[k]:
            low[k].setdefault(n.lower(), []).append(n)
    print('%s at %s: %s' % (REPO, sha[:10], ', '.join('%d %s' % (len(have[k]), k) for k in KINDS)))

    dat = get(DAT).decode('utf-8')
    by_set = {}
    for m in re.finditer(r'game \(\s*name "([^"]*)".*?rom \( name "([^"]+)\.neo"', dat, re.S):
        by_set.setdefault(m.group(2), m.group(1))

    for s, n in also.items():
        if s not in {g[0] for g in tables.GAMES} or not any(n in have[k] for k in KINDS):
            sys.exit('online_names.txt: no such set or picture: %s, %s' % (s, n))
    for s, k in parents:
        if k not in KINDS or not any(g[0] == s and g[4] >= 0 for g in tables.GAMES):
            sys.exit('online_names.txt: no such clone or kind: %s, %s' % (s, k))

    def names(set_name):
        out = [None] * len(KINDS)
        game = by_set.get(set_name)
        for i, k in enumerate(KINDS):
            if (set_name, k) in parents:
                continue
            f = unsafe(game) if game is not None else None
            if f in have[k]:
                out[i] = f
            elif f and len(low[k].get(f.lower(), [])) == 1:
                out[i] = low[k][f.lower()][0]
            elif also.get(set_name) in have[k]:
                out[i] = also[set_name]
        return out

    rows = []
    for g in tables.GAMES:
        own = names(g[0])
        parent = names(tables.GAMES[g[4]][0]) if g[4] >= 0 else [None] * len(KINDS)
        n = [a or b for a, b in zip(own, parent)]
        if any(n):
            rows.append((g[0], n, not any(own)))
    rows.sort(key=lambda r: r[0].encode('utf-8'))
    print('%d of the table\'s %d sets have pictures (%d through their parent): %s' % (
        len(rows), len(tables.GAMES), sum(1 for r in rows if r[2]),
        ', '.join('%d %s' % (sum(1 for r in rows if r[1][i]), k) for i, k in enumerate(KINDS))))

    h = ['/* Generated by tools/mkonline.py from libretro-thumbnails (github.com/libretro-thumbnails) and',
         " * libretro-database's SNK - Neo Geo.dat. Do not edit.",
         " * The pictures libretro-thumbnails has of each set of ngoTool's game table (a clone without its own:",
         " * its parent's), by their names there (without .png); NULL: none. In strcmp() order of the set. */",
         '#ifndef NGT_ONLINE_NAMES_H', '#define NGT_ONLINE_NAMES_H', '',
         '#define NGT_ONLINE_REPO "%s"' % REPO, '#define NGT_ONLINE_COMMIT "%s"' % sha, '',
         'typedef struct', '{', '    const char *set;', '    const char *name[3]; /* Named_Titles, Named_Snaps, Named_Boxarts */',
         '} ngt_online_name_t;', '', 'static const ngt_online_name_t ngt_online_names[] = {']
    for s, n, _ in rows:
        h.append('    {%s, {%s}},' % (c_str(s), ', '.join(c_str(x) for x in n)))
    h += ['};', '#define NGT_ONLINE_COUNT %d' % len(rows), '']

    cd_sha, cd_have = listing(CD_REPO)
    discs = sorted(set().union(*cd_have.values()), key=lambda n: n.encode('utf-8'))
    disc_rows = [(n, sum(1 << i for i, k in enumerate(KINDS) if n in cd_have[k])) for n in discs]
    print('%s at %s: %d discs, %s' % (CD_REPO, cd_sha[:10], len(disc_rows),
                                      ', '.join('%d %s' % (len(cd_have[k]), k) for k in KINDS)))
    h += ['/* The pictures libretro-thumbnails has of the Neo Geo CD discs, by their names there (without',
          ' * .png): bit k of kinds for kind k (Named_Titles, Named_Snaps, Named_Boxarts). In strcmp() order. */',
          '#define NGT_ONLINE_CD_REPO "%s"' % CD_REPO, '#define NGT_ONLINE_CD_COMMIT "%s"' % cd_sha, '',
          'typedef struct', '{', '    const char *name;', '    unsigned char kinds;', '} ngt_online_disc_t;', '',
          'static const ngt_online_disc_t ngt_online_discs[] = {']
    for n, k in disc_rows:
        h.append('    {%s, %d},' % (c_str(n), k))
    h += ['};', '#define NGT_ONLINE_DISC_COUNT %d' % len(disc_rows), '']
    for d, n in disc_also.items():
        if not any(n in cd_have[k] for k in KINDS):
            sys.exit('online_names.txt: no such picture: %s' % n)
    also_rows = sorted(((unsafe(d), n) for d, n in disc_also.items()), key=lambda r: r[0].encode('utf-8'))
    h += ['/* Discs whose pictures have another name there (tools/online_names.txt), as the names there are',
          ' * written ("_" for some characters) */',
          'static const struct', '{', '    const char *disc, *name;', '} ngt_online_disc_also[] = {']
    for d, n in also_rows:
        h.append('    {%s, %s},' % (c_str(d), c_str(n)))
    h += ['};', '#define NGT_ONLINE_ALSO_COUNT %d' % len(also_rows), '', '#endif', '']
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(h))
    print(OUT)

    py = ['"""Generated by tools/mkonline.py from libretro-thumbnails (github.com/libretro-thumbnails) and',
          "libretro-database's SNK - Neo Geo.dat. Do not edit. As ngt_online_names.h: the pictures",
          "libretro-thumbnails has of each set of ngoTool's game table (a clone without its own: its parent's)",
          'and of each Neo Geo CD disc, by their names there (without .png)."""', '',
          'REPO = %r' % REPO, 'COMMIT = %r' % sha, '',
          '# set: (Named_Titles, Named_Snaps, Named_Boxarts), None: none', 'NAMES = {']
    for s_, n, _ in rows:
        py.append('    %r: (%s),' % (s_, ', '.join(repr(x) for x in n)))
    py += ['}', '', 'CD_REPO = %r' % CD_REPO, 'CD_COMMIT = %r' % cd_sha, '',
           '# (name, kinds): bit k for kind k, in the order of their UTF-8 bytes', 'DISCS = [']
    for n, k in disc_rows:
        py.append('    (%r, %d),' % (n, k))
    py += [']', '', '# discs whose pictures have another name there (tools/online_names.txt)', 'DISC_ALSO = [']
    for d, n in also_rows:
        py.append('    (%r, %r),' % (d, n))
    py += [']', '']
    with open(OUT_PY, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(py))
    print(OUT_PY)


if __name__ == '__main__':
    main()
