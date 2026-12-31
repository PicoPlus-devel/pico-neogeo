#!/usr/bin/env python3
"""Makes the game info of NeoGeoMetadata.zip, from IGDB (igdb.com): the
year, maker, rating, genres and description of each Neo Geo game, for
picoNeoGeo's carousel. Run by whoever makes the zip, not by users.

    tools/mkinfo.py <redump.dat> <outdir>

<redump.dat>: Redump's list of the Neo Geo CD discs as libretro-database has
it (metadat/redump/SNK - Neo Geo CD.dat). It needs an IGDB account: the
Client ID and secret of a Twitch application (dev.twitch.tv/console), in
NGT_IGDB_ID and NGT_IGDB_SECRET. Writes:
  - <outdir>/neogeo/info.tsv: a line for each MAME parent set of the game
    table (tools/ngotool/py/ngotool/tables.py); a clone takes its parent's;
  - <outdir>/neogeocd/info.tsv: a line for each Redump disc, by its name
    (the name of its .cue sheet, by which the board finds it), and the same
    line by the older names tools/cd_names.txt gives;
and lists the sets and discs without a game on IGDB.

A set or disc is looked for on IGDB by its title on the Neo Geo platforms,
and taken only when IGDB's name of the game, or one of its other names, is
that title; tools/igdb_matches.txt gives the ones that are not, and those
that have none. tools/info_texts.txt has the genres and descriptions of the
games IGDB has none of.

info.tsv: three "#" lines, then a line a game, in strcmp() order: name TAB
IGDB id TAB year TAB maker TAB rating (0-100, or empty) TAB genres (", "
between them) TAB description (plain ASCII, at most 4000 bytes, "\\n" for a
line break, "\\\\" for "\\"). A cartridge's year and maker are MAME's; a
disc's year is that of its Neo Geo CD release, its maker that of a cartridge
of the same game.
"""
import datetime
import json
import os
import re
import sys
import time
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, 'ngotool', 'py'))
from ngotool import tables  # noqa: E402

MVS, AES, CD = 79, 80, 136  # IGDB's platforms of the Neo Geo
TOKEN_URL = 'https://id.twitch.tv/oauth2/token'
API_URL = 'https://api.igdb.com/v4/'
GAP = 0.26  # IGDB: at most 4 requests a second
TEXT_MAX = 4000
FILE = 'info.tsv'


# --- IGDB ------------------------------------------------------------------------

class Account:
    def __init__(self, cid, secret):
        self.id, self.secret, self.token, self.last = cid, secret, '', 0.0


def _post(a, url, headers, body):
    wait = a.last + GAP - time.monotonic()
    if wait > 0:
        time.sleep(wait)
    h = {'User-Agent': 'pico-neogeo mkinfo.py'}
    h.update(headers)
    try:
        req = urllib.request.Request(url, data=body.encode('utf-8'), method='POST', headers=h)
        with urllib.request.urlopen(req, timeout=60) as r:
            return 0, r.read(16 << 20)
    except urllib.error.HTTPError as e:
        return e.code, None
    finally:
        a.last = time.monotonic()


def query(a, endpoint, body):
    """an Apicalypse query to an endpoint: its answer, parsed"""
    for attempt in range(6):
        if not a.token:
            status, data = _post(a, TOKEN_URL, {'Content-Type': 'application/x-www-form-urlencoded'},
                                 'client_id=%s&client_secret=%s&grant_type=client_credentials' % (a.id, a.secret))
            if status:
                sys.exit('Twitch does not take this Client ID and secret (HTTP %d)' % status)
            a.token = json.loads(data)['access_token']
        status, data = _post(a, API_URL + endpoint, {'Client-ID': a.id, 'Authorization': 'Bearer ' + a.token,
                                                     'Accept': 'application/json'}, body)
        if not status:
            return json.loads(data)
        if status == 401:
            a.token = ''
        elif status == 429:
            time.sleep(attempt + 1)
        else:
            sys.exit('IGDB: HTTP %d' % status)
    sys.exit('IGDB is busy: try again later')


# --- Which IGDB game each set and disc is ----------------------------------------------

def norm(s):
    """a title as compared: lower case, letters and digits, no leading "the" """
    s = s.lower().replace('&', ' and ')
    s = re.sub(r'[^a-z0-9]+', ' ', s).strip()
    return re.sub(r'^the ', '', s)


def cart_titles(title):
    """the titles to look for of a set: each of its " / " names, without
    MAME's brackets, whole and up to its first " - " """
    out = []
    for alt in title.split(' / '):
        alt = re.sub(r'\s*\([^)]*\)', '', alt).strip()
        out += [alt, alt.split(' - ')[0].strip()]
    return list(dict.fromkeys(v for v in out if v))


def disc_titles(name):
    """the titles to look for of a Redump name: without its brackets, each
    " ~ " name, "X, The" as "The X", whole and up to its first " - " """
    out = []
    for alt in re.sub(r'\s*\([^)]*\)', '', name).strip().split(' ~ '):
        alt = alt.strip()
        m = re.match(r'(.*), The( - .*)?$', alt)
        if m:
            alt = 'The ' + m.group(1) + (m.group(2) or '')
        out += [alt, alt.split(' - ')[0].strip()]
    return list(dict.fromkeys(v for v in out if v))


def look(a, titles):
    """the id of the first game on a Neo Geo platform whose name is one of titles, or None"""
    for t in titles:
        q = 'search "%s"; fields name,alternative_names.name; where platforms = (%d,%d,%d); limit 10;' % (
            t.replace('"', ''), MVS, AES, CD)
        for g in query(a, 'games', q):
            names = [g.get('name', '')] + [x.get('name', '') for x in g.get('alternative_names') or []]
            if any(norm(n) == norm(t) for n in names):
                return g['id']
    return None


def read_matches():
    out = {}
    with open(os.path.join(HERE, 'igdb_matches.txt'), encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if line and not line.startswith('#'):
                kind, name, gid, _ = line.split('\t')
                out[(kind, name)] = None if gid == '-' else int(gid)
    return out


# --- The text ----------------------------------------------------------------------------

_LATIN1 = ('A', 'A', 'A', 'A', 'A', 'A', 'AE', 'C', 'E', 'E', 'E', 'E', 'I', 'I', 'I', 'I',
           'D', 'N', 'O', 'O', 'O', 'O', 'O', 'x', 'O', 'U', 'U', 'U', 'U', 'Y', 'Th', 'ss',
           'a', 'a', 'a', 'a', 'a', 'a', 'ae', 'c', 'e', 'e', 'e', 'e', 'i', 'i', 'i', 'i',
           'd', 'n', 'o', 'o', 'o', 'o', 'o', '/', 'o', 'u', 'u', 'u', 'u', 'y', 'th', 'y')
_OTHERS = {
    0xa0: ' ', 0xa9: '(c)', 0xab: '"', 0xae: '(R)', 0xb2: '2', 0xb3: '3', 0xb4: "'", 0xb9: '1', 0xbb: '"',
    0xbc: '1/4', 0xbd: '1/2', 0xbe: '3/4', 0x100: 'A', 0x101: 'a', 0x112: 'E', 0x113: 'e', 0x12a: 'I',
    0x12b: 'i', 0x141: 'L', 0x142: 'l', 0x14c: 'O', 0x14d: 'o', 0x152: 'OE', 0x153: 'oe', 0x160: 'S',
    0x161: 's', 0x16a: 'U', 0x16b: 'u', 0x178: 'Y', 0x17d: 'Z', 0x17e: 'z', 0x2010: '-', 0x2011: '-',
    0x2012: '-', 0x2013: '-', 0x2014: '-', 0x2015: '-', 0x2018: "'", 0x2019: "'", 0x201a: "'", 0x201b: "'",
    0x201c: '"', 0x201d: '"', 0x201e: '"', 0x201f: '"', 0x2022: '*', 0x2026: '...', 0x2032: "'",
    0x2033: '"', 0x2122: '(TM)', 0x2212: '-', 0x2605: '*', 0x2606: '*', 0x3000: ' ',
}

# IGDB's genres as the carousel shows them
_GENRES = {
    "Hack and slash/Beat 'em up": "Beat 'em up", 'Role-playing (RPG)': 'RPG', 'Card & Board Game': 'Card & board',
    'Quiz/Trivia': 'Quiz', 'Sport': 'Sports', 'Tactical': 'Tactics', 'Simulator': 'Simulation',
    'Real Time Strategy (RTS)': 'Strategy', 'Turn-based strategy (TBS)': 'Strategy', 'Point-and-click': 'Adventure',
}


def _cp_ascii(ch):
    c = ord(ch)
    if ch in '\t\r':
        return ' ' if ch == '\t' else ''
    if ch == '\n' or 0x20 <= c < 0x7f:
        return ch
    if 0xc0 <= c <= 0xff:
        return _LATIN1[c - 0xc0]
    if 0xff01 <= c <= 0xff5e:  # full-width ASCII
        return chr(c - 0xfee0)
    return _OTHERS.get(c, '')


def ascii_text(text):
    """text in plain ASCII: letters with accents without them, typographic
    quotes and dashes plain, other characters left out (and brackets left
    empty by that), spaces single, at most two line breaks in a row"""
    out = []
    newlines = 0
    for c in ''.join(_cp_ascii(ch) for ch in text):
        if c == ' ' and (not out or out[-1] in ' \n'):
            continue
        if c == '\n':
            while out and out[-1] == ' ':
                out.pop()
            if not out:
                continue
            newlines += 1
            if newlines > 2:
                continue
        else:
            newlines = 0
        if c == ')':
            b = len(out)
            while b and out[b - 1] == ' ':
                b -= 1
            if b and out[b - 1] == '(':
                del out[b - 1:]
                while out and out[-1] == ' ':
                    out.pop()
                continue
        out.append(c)
    while out and out[-1] in ' \n':
        out.pop()
    return ''.join(out)


def description(text):
    a = ascii_text(text)
    if len(a) > TEXT_MAX:
        n = TEXT_MAX - 3
        while n > TEXT_MAX // 2 and a[n] not in ' \n':
            n -= 1
        while n and a[n - 1] in ' \n':
            n -= 1
        a = a[:n] + '...'
    return a.replace('\\', '\\\\').replace('\n', '\\n')


def igdb_year(g, disc):
    """the year of its first release on the Neo Geo CD (a disc) or MVS/AES, else of its first release"""
    year = 0
    for r in g.get('release_dates') or ():
        p, y = r.get('platform'), r.get('y')
        if isinstance(p, int) and isinstance(y, int) and (p == CD if disc else p in (MVS, AES)):
            if not year or y < year:
                year = y
    f = g.get('first_release_date')
    if not year and isinstance(f, int):
        year = (datetime.datetime(1970, 1, 1) + datetime.timedelta(seconds=f)).year
    return year


def igdb_maker(g):
    for role in ('developer', 'publisher'):
        for c in g.get('involved_companies') or ():
            n = (c.get('company') or {}).get('name')
            if c.get(role) is True and isinstance(n, str):
                return ascii_text(n)[:79]
    return ''


def igdb_genres(g):
    shown = []
    for e in g.get('genres') or ():
        a = ascii_text(_GENRES.get(e.get('name', ''), e.get('name', '')))
        if a and a not in shown:
            shown.append(a)
    plain = ('Arcade', 'Indie')  # say little next to another genre
    specific = any(s not in plain for s in shown)
    return ', '.join(s for s in shown if not specific or s not in plain)


def read_cd_names():
    """[(a disc's older Redump name, its name now)]"""
    out = []
    with open(os.path.join(HERE, 'cd_names.txt'), encoding='utf-8') as f:
        for line in f:
            line = line.rstrip('\n')
            if line and not line.startswith('#'):
                old, now = line.split('\t')
                out.append((old, now))
    return out


def read_texts():
    """{IGDB id: (genres, description)}, for what IGDB does not have"""
    out = {}
    with open(os.path.join(HERE, 'info_texts.txt'), encoding='ascii') as f:
        for line in f:
            line = line.rstrip('\n')
            if line and not line.startswith('#'):
                gid, genres, text = line.split('\t')
                out[int(gid)] = (genres, text)
    return out


def tsv_name(s):
    return s.replace('\t', ' ').replace('\n', ' ')


def write(path, rows):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='ascii', newline='\n') as f:
        f.write("# picoNeoGeo's game info, from IGDB (igdb.com), made by tools/mkinfo.py on %s.\n"
                "# A line a game; a cartridge's clone takes its parent set's line.\n"
                "# name\tIGDB\tyear\tmaker\trating\tgenres\tdescription\n"
                % datetime.date.today().isoformat())
        for r in sorted(rows, key=lambda r: r[0].encode('utf-8')):
            f.write('\t'.join(str(x) for x in r) + '\n')


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    cid, secret = os.environ.get('NGT_IGDB_ID', ''), os.environ.get('NGT_IGDB_SECRET', '')
    if not cid or not secret:
        sys.exit('no IGDB account: NGT_IGDB_ID and NGT_IGDB_SECRET')
    a = Account(cid, secret)
    discs = sorted(set(re.findall(r'^game \(\n\tname "([^"]+)"', open(sys.argv[1], encoding='utf-8').read(), re.M)))
    if not discs:
        sys.exit('%s: no discs in it' % sys.argv[1])
    sets = [(i, g) for i, g in enumerate(tables.GAMES) if g[4] == -1]
    matches = read_matches()
    found = {'cart': {}, 'disc': {}}
    without = []
    items = [('cart', g[0], cart_titles(g[1]), g[1]) for _, g in sets] + [('disc', d, disc_titles(d), d) for d in discs]
    for n, (kind, name, titles, shown) in enumerate(items, 1):
        gid = matches.pop((kind, name)) if (kind, name) in matches else look(a, titles)
        if gid:
            found[kind][name] = gid
        else:
            without.append('%s %s' % (kind, shown))
        if n % 50 == 0:
            print('matched %d of %d' % (n, len(items)), flush=True)
    if matches:
        sys.exit('igdb_matches.txt: not a parent set or Redump name: %s' % ', '.join(n for _, n in matches))
    ids = sorted(set(found['cart'].values()) | set(found['disc'].values()))
    games = {}
    for i in range(0, len(ids), 500):
        for g in query(a, 'games', 'fields name,first_release_date,genres.name,total_rating,summary,'
                       'involved_companies.company.name,involved_companies.developer,'
                       'involved_companies.publisher,release_dates.platform,release_dates.y; '
                       'where id = (%s); limit 500;' % ','.join(map(str, ids[i:i + 500]))):
            games[g['id']] = g
    set_of = {g[0]: i for i, g in enumerate(tables.GAMES)}
    maker_of_id = {}
    for name, gid in found['cart'].items():
        maker_of_id.setdefault(gid, ascii_text(tables.GAMES[set_of[name]][2]))

    texts = read_texts()

    def row(name, gid, year, maker):
        g = games.get(gid)
        if g is None:
            return None
        r = g.get('total_rating')
        rating = int(r + 0.5) if isinstance(r, (int, float)) else ''
        text = description(g['summary']) if isinstance(g.get('summary'), str) else ''
        genres, own = texts.get(gid, ('', ''))
        return (tsv_name(name), gid, year or '', maker, rating, igdb_genres(g) or genres, text or own)

    carts = [row(n, gid, tables.GAMES[set_of[n]][3], ascii_text(tables.GAMES[set_of[n]][2]))
             for n, gid in found['cart'].items()]
    cds = [row(n, gid, igdb_year(games.get(gid, {}), True), maker_of_id.get(gid) or igdb_maker(games.get(gid, {})))
           for n, gid in found['disc'].items()]
    carts, cds = [r for r in carts if r], [r for r in cds if r]
    by_name = {r[0]: r for r in cds}
    for old, now in read_cd_names():
        if now in by_name and old not in by_name:
            by_name[old] = (old,) + by_name[now][1:]
    cds = list(by_name.values())
    write(os.path.join(sys.argv[2], 'neogeo', FILE), carts)
    write(os.path.join(sys.argv[2], 'neogeocd', FILE), cds)
    allr = carts + cds
    print('%d of %d sets and %d of %d discs have their info (%d disc lines with the older names; '
          '%d with a description, %d with a rating)' % (
        len(carts), len(sets), len(found['disc']), len(discs), len(cds), sum(1 for r in allr if r[6]), sum(1 for r in allr if r[4] != '')))
    print('without a game on IGDB:')
    for w in without:
        print('  ' + w)


if __name__ == '__main__':
    main()
