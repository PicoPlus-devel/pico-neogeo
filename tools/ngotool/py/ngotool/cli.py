"""ngoTool's command line (ngt_cli.h), the same as ngoTool.exe's:

    ngotool convert SOURCE... (--card ROOT [--get-bios] | --out DIR) [--sets A,B] [--list] [--force]
    ngotool list SOURCE...
    ngotool pictures ROOT [--zip FILE] [--force] [--replace-mine] [--get-bios]
"""
import sys

from . import VERSION, bios, convert, job, ngo, pictures
from .mame import _ieq


def _usage(say):
    say('ngoTool %s: the optimized copies (.NGO) of Neo Geo games for picoNeoGeo, made on a PC' % VERSION)
    say('usage: ngotool convert SOURCE... (--card ROOT [--get-bios] | --out DIR) [--sets A,B] [--list] [--force]')
    say('       ngotool list SOURCE...')
    say('       ngotool pictures ROOT [--zip FILE] [--force] [--replace-mine] [--get-bios]')
    say('SOURCE: a game (Darksoft or MAME folder, .neo file, MAME zip) or a folder of games')
    say('--card ROOT  the SD card: copies to ROOT/roms/neogeo/<set>/<set>.NGO')
    say("--out DIR    copies to DIR/<set>/<set>.NGO (copy DIR's folders to /roms/neogeo on the card)")
    say('--sets A,B   only these sets')
    say('--force      make copies that are current again; pictures: check every picture again')
    say('--get-bios   download the BIOS files the SD card lacks to ROOT/bios: the UniBIOS (uni-bios.rom),')
    say('             sfix.sfix and sm1.sm1 for arcade mode (MVS), and when the card has /roms/neogeocd the')
    say('             UniBIOS CD (uni-bioscd.rom), files that are copyright of their manufacturers')
    say('pictures: the standard carousel pictures of the newest release onto the SD card at ROOT, the cartridges\' and the discs\'')
    say('--zip FILE       from this %s instead' % pictures.ASSET)
    say('--replace-mine   also replace pictures you picked or made yourself')
    return 2


def _card_bios(say, card, get):
    """the BIOS files the card lacks: downloaded (get), else named. The
    number missing (not get) or not downloaded (get)."""
    lack = bios.missing(card)
    if not get:
        if lack:
            say('The card lacks %s (picoNeoGeo looks in /bios and /roms/neogeo, for the CD BIOS in /bios and /roms/neogeocd): '
                '--get-bios downloads %s to /bios.' % (', '.join(bios.name(i) for i in lack),
                                                      'them' if len(lack) > 1 else 'it'))
        return len(lack)
    if lack:
        say(bios.COPYRIGHT)
    failed = 0
    for i in lack:
        try:
            say('%s from %s: %s' % (bios.name(i), bios.site(i), bios.download(card, i)))
        except pictures._Error as e:
            say('%s: not downloaded: %s' % (bios.name(i), e.args[0]))
            failed += 1
    return failed


def _in_sets(sets, g):
    if sets is None:
        return True
    return any(_ieq(g.set, s) or _ieq(g.name, s) for s in sets.split(','))


def _list(say, games, sets):
    n = 0
    for g in games:
        if not _in_sets(sets, g):
            continue
        kb = sum(g.size) >> 10
        say('%-12s %-15s %6u KB  %4s %-20.20s %s%s' % (g.set, 'copy' if g.copy_only else convert.FORM_NAME[g.form],
                                                      kb, g.year, g.maker, g.title,
                                                      " (not in MAME's list)" if g.id < 0 else ''))
        n += 1
    say('%d games' % n)
    return 0


def _convert(say, games, card, outdir, sets, force, get_bios):
    try:
        d = job.Dest(card, outdir, make=True)
    except OSError as x:
        say(str(x))
        return 1
    say(d.banner())
    if card is not None:
        _card_bios(say, card, get_bios)
    made = current = failed = skipped = 0
    for g in games:
        if not _in_sets(sets, g):
            continue
        state, note = d.state(g)
        if note:
            say(note)
        if state == job.ONLY_COPY:
            continue
        if state == job.LEFT_OUT:
            skipped += 1
        elif state == job.CURRENT and not force:
            say('%s: current' % g.set)
            current += 1
        elif d.make_copy(g, None, say) > 0:
            made += 1
        else:
            failed += 1
    say('%d made, %d current, %d failed, %d left out' % (made, current, failed, skipped))
    note = d.count_note()
    if note:
        say(note)
    return 1 if failed else 0


def _pictures(say, argv):
    card = zip_path = None
    force = replace_mine = get_bios = False
    i = 2
    while i < len(argv):
        a = argv[i]
        if a == '--zip' and i + 1 < len(argv):
            i += 1
            zip_path = argv[i]
        elif a == '--force':
            force = True
        elif a == '--replace-mine':
            replace_mine = True
        elif a == '--get-bios':
            get_bios = True
        elif a.startswith('--') or card is not None:
            return _usage(say)
        else:
            card = a
        i += 1
    if card is None:
        return _usage(say)
    _card_bios(say, card, get_bios)
    r = pictures.update(card, zip_path, force, replace_mine, say)
    if r == 0:
        say('Nothing to do (--force checks every picture again).')
    return 1 if r < 0 else 0


def main(argv=None, say=None):
    argv = sys.argv if argv is None else argv
    if say is None:
        def say(line):
            print(line, flush=True)
    if len(argv) < 2:
        return _usage(say)
    cmd = argv[1]
    if cmd == 'pictures':
        return _pictures(say, argv)
    only_list = cmd == 'list'
    if not only_list and cmd != 'convert':
        return _usage(say)
    card = outdir = sets = None
    force = get_bios = False
    src = []
    i = 2
    while i < len(argv):
        a = argv[i]
        more = i + 1 < len(argv)
        if a == '--card' and more:
            i += 1
            card = argv[i]
        elif a == '--out' and more:
            i += 1
            outdir = argv[i]
        elif a == '--sets' and more:
            i += 1
            sets = argv[i]
        elif a == '--list':
            only_list = True
        elif a == '--force':
            force = True
        elif a == '--get-bios':
            get_bios = True
        elif a.startswith('--'):
            return _usage(say)
        else:
            src.append(a)
        i += 1
    if not src or (not only_list and (card is None) == (outdir is None)) or (get_bios and card is None):
        return _usage(say)
    games = job.gather(src, say)
    if only_list:
        return _list(say, games, sets)
    return _convert(say, games, card, outdir, sets, force, get_bios)
