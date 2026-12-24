"""ngoTool's command line (ngt_cli.h), the same as ngoTool.exe's:

    ngotool convert SOURCE... (--card ROOT [--get-bios] | --out DIR) [--sets A,B] [--list] [--force]
    ngotool list SOURCE...
    ngotool discs DISCS... (--card ROOT [--get-bios] | --out DIR) [--list] [--force]
    ngotool pictures ROOT [--zip FILE] [--force] [--replace-mine] [--get-bios]
    ngotool online (--card ROOT | --out DIR) [--kind title|ingame|boxart] [--all]
"""
import sys

from . import VERSION, bios, convert, discs, job, ngo, online, pictures, plat
from .mame import _ieq


def _usage(say):
    say('ngoTool %s: the optimized copies (.NGO) of Neo Geo games for picoNeoGeo, made on a PC' % VERSION)
    say('usage: ngotool convert SOURCE... (--card ROOT [--get-bios] | --out DIR) [--sets A,B] [--list] [--force]')
    say('       ngotool list SOURCE...')
    say('       ngotool discs DISCS... (--card ROOT [--get-bios] | --out DIR) [--list] [--force]')
    say('       ngotool pictures ROOT [--zip FILE] [--force] [--replace-mine] [--get-bios]')
    say('       ngotool online (--card ROOT | --out DIR) [--kind title|ingame|boxart] [--all]')
    say('SOURCE: a game (Darksoft or MAME folder, .neo file, MAME zip) or a folder of games')
    say('--card ROOT  the SD card: copies to ROOT/roms/neogeo/<set>/<set>.NGO')
    say("--out DIR    copies to DIR/<set>/<set>.NGO (copy DIR's folders to /roms/neogeo on the card)")
    say('--sets A,B   only these sets')
    say('discs: Neo Geo CD discs copied as they are: DISCS a disc (a .cue sheet with its tracks, a zip) or a folder')
    say('       of discs; to ROOT/roms/neogeocd/<sheet>/ (--card) or DIR/<sheet>/ (--out), zips unpacked; --list')
    say('       lists them, --force copies discs that are current again')
    say('--force      make copies that are current again; pictures: check every picture again')
    say('--get-bios   download the BIOS files the SD card lacks to ROOT/bios: the UniBIOS (uni-bios.rom),')
    say('             sfix.sfix and sm1.sm1 for arcade mode (MVS), and when the card has /roms/neogeocd the')
    say('             UniBIOS CD (uni-bioscd.rom), files that are copyright of their manufacturers')
    say('pictures: the standard carousel pictures of the newest release onto the SD card at ROOT, the cartridges\' and the discs\'')
    say('--zip FILE       from this %s instead' % pictures.ASSET)
    say('--replace-mine   also replace pictures you picked or made yourself')
    say('online: each game and disc on the SD card at ROOT (or in DIR, as --out makes it) gets its picture')
    say('        from libretro-thumbnails (github.com/libretro-thumbnails): --kind title (the title screen,')
    say('        the default), ingame or boxart; only games without a picture of that kind get one, with')
    say('        --all every game: --all replaces the pictures of that kind the games have')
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
    disk, need = plat.Disk(d.dir), plat.Need()  # room for all of them, or none is made
    for g in games:
        state = d.state(g)[0] if _in_sets(sets, g) else job.LEFT_OUT
        if state in (job.MISSING, job.OLD) or (state == job.CURRENT and force):
            need.add(d.room(g, disk))
    short = need.short(disk, 'game')
    if short:
        say('%s Nothing is converted.' % short)
        return 1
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


def _discs(say, argv):
    card = outdir = None
    force = get_bios = only_list = bad = False
    nsrc = 0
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
        elif a == '--list':
            only_list = True
        elif a == '--force':
            force = True
        elif a == '--get-bios':
            get_bios = True
        elif a.startswith('--'):
            bad = True
        else:
            nsrc += 1
        i += 1
    if (bad or not nsrc or (not only_list and (card is None) == (outdir is None)) or
            (card is not None and outdir is not None) or (get_bios and card is None)):
        return _usage(say)
    found = []
    i = 2
    while i < len(argv):
        a = argv[i]
        if a in ('--card', '--out'):
            i += 1
        elif not a.startswith('--'):
            if not discs.scan(a, found, say):
                say('%s: cannot be read' % a)
        i += 1
    dest = discs.dest(card, outdir) if (card is not None or outdir is not None) else ''
    if only_list:
        what = ('to copy', 'to copy again', 'current', 'left out')
        for d in found:
            head = '%-9s %2d files %7.1f MB' % (discs.FORM_NAME[d.form], len(d.file), d.total / 1048576.0)
            if dest:
                head += '  %-13s' % what[discs.state(dest, d)]
            say('%s  %s%s%s' % (head, d.name, ': ' if d.problem else '', d.problem))
        say('%d discs' % len(found))
        return 0
    if not plat.mkdirs(dest):
        say('%s: cannot be made' % dest)
        return 1
    say(discs.banner(dest))
    if card is not None:
        _card_bios(say, card, get_bios)
    disk, need = plat.Disk(dest), plat.Need()  # room for all of them, or none is copied
    for d in found:
        state = discs.state(dest, d)
        if state in (job.MISSING, job.OLD) or (state == job.CURRENT and force):
            need.add(discs.room(dest, d, disk))
    short = need.short(disk, 'disc')
    if short:
        say('%s Nothing is copied.' % short)
        return 1
    copied = current = failed = skipped = 0
    for d in found:
        state = discs.state(dest, d)
        if state == job.LEFT_OUT:
            say('%s: left out: %s' % (d.name, d.problem))
            skipped += 1
        elif state == job.CURRENT and not force:
            say('%s: current' % d.name)
            current += 1
        elif discs.copy(dest, d, None, say) > 0:
            copied += 1
        else:
            failed += 1
    say('%d copied, %d current, %d failed, %d left out' % (copied, current, failed, skipped))
    if card is not None:
        note = discs.count_note(dest)
        if note:
            say(note)
    return 1 if failed else 0


def _online(say, argv):
    card = outdir = None
    kind, all_ = online.TITLE, False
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
        elif a == '--kind' and more:
            i += 1
            if argv[i] not in online.KIND_KEYS:
                return _usage(say)
            kind = online.KIND_KEYS.index(argv[i])
        elif a == '--all':
            all_ = True
        else:
            return _usage(say)
        i += 1
    if (card is None) == (outdir is None):
        return _usage(say)
    root = card if card is not None else outdir
    say('ngoTool %s: %s from libretro-thumbnails (github.com/libretro-thumbnails) for the games in %s' % (
        VERSION, online.KIND_PLURAL[kind], root))
    status, rep, err = pictures.online_update(root, card is None, kind, all_, say)
    if status < 0:
        say('failed: %s' % err)
    say('%d games: %d written, %d with their picture kept, %d not online, %d failed' % (
        rep.games, rep.written, rep.kept, rep.none, rep.failed))
    return 1 if status < 0 or rep.failed else 0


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
    if cmd == 'discs':
        return _discs(say, argv)
    if cmd == 'online':
        return _online(say, argv)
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
