"""ngoTool's work (ngt_job.h, ngt_job.c): the games of the sources, where
their copies go, which of them to make, and making one."""
import os

from . import VERSION, convert, ngo, plat
from .mame import _ieq

MISSING, OLD, CURRENT, LEFT_OUT, ONLY_COPY = range(5)  # enum ngt_state
STATE_NAME = ('no copy', 'old copy', 'current', 'left out', 'copy only')
MAX_PIECES = 32  # a copy in more pieces gets a warning (sdstream.c MAX_RUNS is 48)


def _add_game(out, g):
    """g into out, unless out has its set: then a source before a copy, else
    the lower form"""
    for j, o in enumerate(out):
        if _ieq(o.set, g.set):
            if (o.copy_only if o.copy_only != g.copy_only else g.form < o.form):
                out[j] = g
            return
    out.append(g)


def gather(src, log=None):
    """the games of the sources: each a game or a folder of games"""
    out = []
    say = log or (lambda line: None)
    for s in src:
        st = plat.stat(s)
        if st is None:
            say('%s: not there' % s)
            continue
        found, err = convert.probe(s)
        for g in found:
            _add_game(out, g)
        if found or not st.dir:
            if not found:
                say('%s: %s' % (s, err or 'not a game'))
            continue
        said = []

        def indented(line, head=s):
            # a folder's lines, under its name (said before the first)
            if not said:
                say('%s:' % head)
                said.append(1)
            say('  ' + line)

        one = convert.scan(s, True, indented)
        for g in one or ():
            _add_game(out, g)
        if not one:
            indented('no games%s%s' % (': ' if err else '', err))
    return out


def _write_names(d, g):
    """romset.xml beside g's copy (convert.names_xml()), unless it holds that
    already: 1 written, 0 not needed, -1 failed"""
    xml = convert.names_xml(g)
    if xml is None:
        return 0
    data = xml.encode('utf-8')
    p = os.path.join(d, 'romset.xml')
    try:
        with open(p, 'rb') as f:
            if f.read(len(data) + 1) == data:
                return 0
    except OSError:
        pass
    try:
        with open(p, 'wb') as f:
            f.write(data)
        return 1
    except OSError:
        return -1


class Dest:
    """where the copies go: a card's /roms/neogeo, or a folder"""

    def __init__(self, card=None, folder=None, make=False):
        self.card = card is not None
        self.dir = os.path.join(card, 'roms', 'neogeo') if card is not None else folder
        st = plat.stat(self.dir)
        if (not st.dir) if st is not None else (make and not plat.mkdirs(self.dir)):
            raise OSError('%s: cannot be made' % self.dir)
        self.on_card = (convert.scan(self.dir, True) or []) if self.card else []

    def copy_path(self, g):
        return os.path.join(self.dir, g.set, g.set + '.NGO')

    def state(self, g):
        """what g's copy here is, and a line for the log ('' none)"""
        if g.copy_only:
            return ONLY_COPY, ''
        note, left_out = '', False
        for o in self.on_card:
            if not _ieq(o.set, g.set) or o.copy_only or o.form > convert.MAMEDIR:
                continue
            if _ieq(o.name, g.set):
                note = ("%s: left out: the card's folder %s holds its files, and the board makes its copy there "
                        "itself" % (g.set, o.name))
                left_out = True
            elif not left_out:
                note = '%s: the card has its files in %s too, which the board lists as well' % (g.set, o.name)
        if left_out:
            return LEFT_OUT, note
        out = self.copy_path(g)
        if convert.current(g, out):
            return CURRENT, note
        return (OLD if plat.stat(out) is not None else MISSING), note

    def room(self, g, disk):
        """ngt_game_room(): what g's copy here takes of the disk"""
        d, out = os.path.join(self.dir, g.set), self.copy_path(g)
        room = disk.on_disk(ngo.layout(g.set, g.size, g.stamp).total)
        if plat.stat(d) is None:
            room += disk.cluster
        st = plat.stat(out)
        if st is not None and not st.dir:
            room -= disk.on_disk(st.size)
        if convert.names_xml(g) and plat.stat(os.path.join(d, 'romset.xml')) is None:
            room += disk.cluster
        return room

    def make_copy(self, g, progress=None, log=None):
        """g's copy: its folder, the copy, its lines for the log. 1: made, 0:
        failed, -1: stopped."""
        say = log or (lambda line: None)
        d = os.path.join(self.dir, g.set)
        out = self.copy_path(g)
        if not plat.mkdirs(d):
            say('%s: failed: %s cannot be made' % (g.set, d))
            return 0
        t0 = plat.now()
        err, h = convert.make(g, out, progress)
        if err == convert.STOPPED:
            say('%s: stopped' % g.set)
            return -1
        if err:
            say('%s: failed: %s (%s)' % (g.set, err, g.path))
            return 0
        say('%s: made from %s, %u KB, data CRC %08x, %.1f s' % (g.set, g.name, h.total >> 10, h.data_crc,
                                                               plat.now() - t0))
        names = _write_names(d, g)
        if names > 0:
            say('%s: romset.xml beside it, with the title %s' % (g.set, g.title))
        elif names < 0:
            say('%s: its romset.xml cannot be written: the board lists it as %s' % (g.set, g.set))
        pieces = plat.extents(out)
        if pieces > MAX_PIECES:
            say('%s: the copy lies in %d pieces on the disk: the board may not read it while the game plays '
                '(empty or format the card, then convert again)' % (g.set, pieces))
        return 1

    def count_note(self):
        """a line when the card holds more games than the board lists, else ''"""
        if not self.card:
            return ''
        n = len(convert.scan(self.dir) or [])
        if n > convert.MAX_GAMES:
            return 'the card holds %d games: the board lists %d of them' % (n, convert.MAX_GAMES)
        return ''

    def banner(self):
        return 'ngoTool %s: copies of NGO layout %u, for picoNeoGeo v0.1 and later, into %s' % (
            VERSION, ngo.LAYOUT, self.dir)
