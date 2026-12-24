/*
 * ngoTool's command line: see ngt_cli.h.
 */
#include "ngt_cli.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ngt_discs.h"
#include "ngt_online.h"
#include "ngt_job.h"
#include "ngt_pictures.h"
#include "ngt_picker.h"
#include "ngt_plat.h"

typedef struct
{
    void (*out)(void *, const char *);
    void *ctx;
} cli_t;

static void say(const cli_t *c, const char *fmt, ...)
{
    char line[2 * NGT_PATH];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    c->out(c->ctx, line);
}

static int usage(const cli_t *c)
{
    say(c, "ngoTool %s: the optimized copies (.NGO) of Neo Geo games for picoNeoGeo, made on a PC", NGT_VERSION);
    say(c, "usage: ngotool convert SOURCE... (--card ROOT [--get-bios] | --out DIR) [--sets A,B] [--list] [--force]");
    say(c, "       ngotool list SOURCE...");
    say(c, "       ngotool discs DISCS... (--card ROOT [--get-bios] | --out DIR) [--list] [--force]");
    say(c, "       ngotool pictures ROOT [--zip FILE] [--force] [--replace-mine] [--get-bios]");
    say(c, "       ngotool online (--card ROOT | --out DIR) [--kind title|ingame|boxart] [--all]");
    say(c, "       ngotool picture SOURCE GAME FRAME --card ROOT [--kind title|ingame|boxart] [--bios FILE] [--get-bios]");
    say(c, "SOURCE: a game (Darksoft or MAME folder, .neo file, MAME zip) or a folder of games");
    say(c, "--card ROOT  the SD card: copies to ROOT/roms/neogeo/<set>/<set>.NGO");
    say(c, "--out DIR    copies to DIR/<set>/<set>.NGO (copy DIR's folders to /roms/neogeo on the card)");
    say(c, "--sets A,B   only these sets");
    say(c, "discs: Neo Geo CD discs copied as they are: DISCS a disc (a .cue sheet with its tracks, a zip) or a folder");
    say(c, "       of discs; to ROOT/roms/neogeocd/<sheet>/ (--card) or DIR/<sheet>/ (--out), zips unpacked; --list");
    say(c, "       lists them, --force copies discs that are current again");
    say(c, "--force      make copies that are current again; pictures: check every picture again");
    say(c, "--get-bios   download the BIOS files the SD card lacks to ROOT/bios: the UniBIOS (uni-bios.rom),");
    say(c, "             sfix.sfix and sm1.sm1 for arcade mode (MVS), and when the card has /roms/neogeocd the");
    say(c, "             UniBIOS CD (uni-bioscd.rom), files that are copyright of their manufacturers");
    say(c, "pictures: the standard carousel pictures of the newest release onto the SD card at ROOT, the cartridges' and the discs'");
    say(c, "--zip FILE       from this %s instead", NGT_PICTURES_ASSET);
    say(c, "--replace-mine   also replace pictures you picked or made yourself");
    say(c, "online: each game and disc on the SD card at ROOT (or in DIR, as --out makes it) gets its picture");
    say(c, "        from libretro-thumbnails (github.com/libretro-thumbnails): --kind title (the title screen,");
    say(c, "        the default), ingame or boxart; only games without a picture of that kind get one, with");
    say(c, "        --all every game: --all replaces the pictures of that kind the games have");
    say(c, "picture: frame FRAME of a game's attract mode (from power on, %d to %d, a disc's to %d) as its",
        NGT_FIRST_FRAME, NGT_LAST_FRAME, NGT_LAST_DISC_FRAME);
    say(c, "         carousel picture on the SD card at ROOT, kept by the standard set; GAME a cartridge's set or a");
    say(c, "         disc's sheet without .cue; --kind the picture it is for (the title screen by default); the");
    say(c, "         BIOS from the card, the game's folder, or --bios FILE (uni-bios.rom, for a disc a CD BIOS,");
    say(c, "         or a zip holding it)");
    return 2;
}

/* The BIOS files the card at root lacks: downloaded (get), else named. 0:
 * the card has them all. */
static int card_bios(const cli_t *c, const char *root, int get)
{
    const int missing = ngt_bios_missing(root);
    char names[128] = "", path[NGT_PATH], err[512];
    int failed = 0;
    if (get && missing)
        say(c, "%s", NGT_BIOS_COPYRIGHT);
    for (int i = 0; i < NGT_BIOS_FILES; i++)
        if (missing & 1 << i)
        {
            if (!get)
            {
                snprintf(names + strlen(names), sizeof(names) - strlen(names), "%s%s", names[0] ? ", " : "",
                         ngt_bios_name(i));
                continue;
            }
            uint8_t *b = ngt_bios_download(root, i, NULL, NULL, path, sizeof(path), err, sizeof(err));
            if (b)
                say(c, "%s from %s: %s", ngt_bios_name(i), ngt_bios_site(i), path);
            else
                say(c, "%s: not downloaded: %s", ngt_bios_name(i), err);
            failed += !b;
            free(b);
        }
    if (!get && missing)
        say(c, "The card lacks %s (picoNeoGeo looks in /bios and /roms/neogeo, for the CD BIOS in /bios and /roms/neogeocd): "
               "--get-bios downloads %s to /bios.",
            names, missing & (missing - 1) ? "them" : "it");
    return get ? failed : missing;
}

static int in_sets(const char *sets, const ngt_game_t *g)
{
    if (!sets)
        return 1;
    for (const char *s = sets; *s;)
    {
        const char *e = strchr(s, ',');
        const size_t l = e ? (size_t)(e - s) : strlen(s);
        if ((strlen(g->set) == l && !strncasecmp(g->set, s, l)) || (strlen(g->name) == l && !strncasecmp(g->name, s, l)))
            return 1;
        s += l + (e ? 1 : 0);
    }
    return 0;
}

static uint32_t total_kb(const ngt_game_t *g)
{
    uint64_t t = 0;
    for (int r = 0; r < NGO_REGIONS; r++)
        t += g->size[r];
    return (uint32_t)(t >> 10);
}

static void list_games(const cli_t *c, const ngt_list_t *list, const char *sets)
{
    int n = 0;
    for (int i = 0; i < list->n; i++)
    {
        const ngt_game_t *g = &list->g[i];
        if (!in_sets(sets, g))
            continue;
        say(c, "%-12s %-15s %6u KB  %4s %-20.20s %s%s", g->set, g->copy_only ? "copy" : ngt_form_name[g->form],
            total_kb(g), g->year, g->maker, g->title, g->id < 0 ? " (not in MAME's list)" : "");
        n++;
    }
    say(c, "%d games", n);
}

static int convert(const cli_t *c, const ngt_list_t *list, const char *card, const char *outdir, const char *sets,
                   int force, int get_bios)
{
    ngt_dest_t d;
    char line[2 * NGT_PATH];
    if (ngt_dest_open(&d, card, outdir, 1) != 0)
    {
        say(c, "%s: cannot be made", d.dir);
        return 1;
    }
    ngt_banner(&d, line, sizeof(line));
    say(c, "%s", line);
    if (card)
        card_bios(c, card, get_bios);
    /* room for all of them, or none is made */
    ngt_disk_t k;
    ngt_need_t need = {0};
    ngt_disk(d.dir, &k);
    for (int i = 0; i < list->n; i++)
    {
        const ngt_game_t *g = &list->g[i];
        const int state = in_sets(sets, g) ? ngt_dest_state(&d, g, NULL, 0) : NGT_LEFT_OUT;
        if (state == NGT_MISSING || state == NGT_OLD || (state == NGT_CURRENT && force))
            ngt_need_add(&need, ngt_game_room(&d, g, &k));
    }
    if (!ngt_enough(&need, &k, "game", line, sizeof(line)))
    {
        say(c, "%s Nothing is converted.", line);
        ngt_dest_close(&d);
        return 1;
    }
    int made = 0, current = 0, failed = 0, skipped = 0;
    for (int i = 0; i < list->n; i++)
    {
        const ngt_game_t *g = &list->g[i];
        if (!in_sets(sets, g))
            continue;
        const int state = ngt_dest_state(&d, g, line, sizeof(line));
        if (line[0])
            say(c, "%s", line);
        if (state == NGT_ONLY_COPY)
            continue; /* nothing to make it from */
        if (state == NGT_LEFT_OUT)
            skipped++;
        else if (state == NGT_CURRENT && !force)
        {
            say(c, "%s: current", g->set);
            current++;
        }
        else if (ngt_make_copy(&d, g, NULL, NULL, c->out, c->ctx) > 0)
            made++;
        else
            failed++;
    }
    say(c, "%d made, %d current, %d failed, %d left out", made, current, failed, skipped);
    ngt_dest_count(&d, line, sizeof(line));
    if (line[0])
        say(c, "%s", line);
    ngt_dest_close(&d);
    return failed ? 1 : 0;
}

static int pictures(const cli_t *c, int argc, char **argv)
{
    const char *card = NULL, *zip = NULL;
    int force = 0, replace_mine = 0, get_bios = 0;
    for (int i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        if (!strcmp(a, "--zip") && i + 1 < argc)
            zip = argv[++i];
        else if (!strcmp(a, "--force"))
            force = 1;
        else if (!strcmp(a, "--replace-mine"))
            replace_mine = 1;
        else if (!strcmp(a, "--get-bios"))
            get_bios = 1;
        else if ((a[0] == '-' && a[1] == '-') || card)
            return usage(c);
        else
            card = a;
    }
    if (!card)
        return usage(c);
    card_bios(c, card, get_bios);
    const int r = ngt_pictures_update(card, zip, NULL, force, replace_mine, NULL, NULL, c->out, c->ctx);
    if (r == 0)
        say(c, "%s", "Nothing to do (--force checks every picture again).");
    return r < 0 ? 1 : 0;
}

typedef struct
{
    int frame;
    uint16_t pic[NGT_PIC_W * NGT_PIC_H];
    int got;
} grab_t;

static int grab(void *ctx, int f, const uint16_t *fb)
{
    grab_t *g = (grab_t *)ctx;
    if (f != g->frame)
        return 0;
    ngt_shrink(fb, g->pic);
    g->got = 1;
    return 1;
}

/* --kind's word: the kind of picture, -1: none of them */
static int kind_of(const char *key)
{
    for (int k = 0; k < NGT_ONLINE_KINDS; k++)
        if (!strcmp(key, ngt_online_kind_keys[k]))
            return k;
    return -1;
}

/* picture for a Neo Geo CD disc; -1: source has no such disc */
static int disc_picture(const cli_t *c, const char *source, const char *name, int frame, const char *card, int kind,
                        const char *bios_path)
{
    ngt_disc_list_t list = {0};
    ngt_disc_scan(source, &list, NULL, NULL);
    const ngt_disc_t *d = NULL;
    for (int i = 0; i < list.n && !d; i++)
        if (!strcasecmp(list.d[i].name, name))
            d = &list.d[i];
    if (!d)
    {
        ngt_disc_list_free(&list);
        return -1;
    }
    int status = 1;
    char from[NGT_PATH] = "", dest[NGT_PATH], cue[NGT_PATH], temp[NGT_PATH], why[2 * NGT_PATH] = "";
    uint8_t *bios = bios_path ? ngt_cd_bios_file(bios_path)
                              : ngt_find_cd_bios(card, d->form == NGT_DISC_ZIP ? NULL : d->where, from, sizeof(from));
    grab_t *gr = (grab_t *)calloc(1, sizeof(grab_t));
    ngt_disc_dest(dest, sizeof(dest), card, NULL);
    if (!bios)
        say(c, "%s", bios_path ? "--bios: not a Neo Geo CD BIOS (uni-bioscd.rom, 512 KB, or a zip holding it)"
                               : "no Neo Geo CD BIOS (uni-bioscd.rom or its zip) on the card or beside the disc: give "
                                 "--bios FILE, or --get-bios");
    else if (!gr || ngt_disc_open(dest, d, cue, sizeof(cue), temp, sizeof(temp), NULL, NULL, why, sizeof(why)) != 1)
        say(c, "%s", gr ? why : "out of memory");
    else
    {
        say(c, "%s: frame %d, with the BIOS of %s", d->name, frame, bios_path ? bios_path : from);
        gr->frame = frame;
        if (!ngt_run_disc(cue, bios, frame, 1, frame, grab, gr, why, sizeof(why)) || !gr->got)
            say(c, "%s: %s", d->name, why[0] ? why : "the disc does not run");
        else if (ngt_picker_write_disc(card, d->name, kind, gr->pic, c->out, c->ctx, why, sizeof(why)) < 0)
            say(c, "%s", why);
        else
            status = 0;
        ngt_disc_close(d, temp);
    }
    free(gr);
    free(bios);
    ngt_disc_list_free(&list);
    return status;
}

static int picture(const cli_t *c, int argc, char **argv)
{
    const char *arg[3] = {NULL, NULL, NULL}, *card = NULL, *bios_path = NULL;
    int nargs = 0, get_bios = 0, kind = NGT_ONLINE_TITLE;
    for (int i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        if (!strcmp(a, "--card") && i + 1 < argc)
            card = argv[++i];
        else if (!strcmp(a, "--bios") && i + 1 < argc)
            bios_path = argv[++i];
        else if (!strcmp(a, "--kind") && i + 1 < argc)
            kind = kind_of(argv[++i]);
        else if (!strcmp(a, "--get-bios"))
            get_bios = 1;
        else if ((a[0] == '-' && a[1] == '-') || nargs == 3)
            return usage(c);
        else
            arg[nargs++] = a;
    }
    char *end;
    const long frame = nargs == 3 ? strtol(arg[2], &end, 10) : -1;
    if (!card || nargs != 3 || *end || frame < 0 || frame > NGT_LAST_DISC_FRAME || kind < 0)
        return usage(c);
    if (get_bios)
        card_bios(c, card, 1);
    const int disc = disc_picture(c, arg[0], arg[1], (int)frame, card, kind, bios_path);
    if (disc >= 0)
        return disc;
    ngt_list_t list = {0};
    ngt_gather(&arg[0], 1, &list, c->out, c->ctx);
    const ngt_game_t *g = NULL;
    for (int i = 0; i < list.n && !g; i++)
        if (in_sets(arg[1], &list.g[i]))
            g = &list.g[i];
    int status = 1;
    char from[NGT_PATH] = "", why[256];
    uint8_t *bios = NULL, *copy = NULL;
    ngo_header_t h;
    if (!g)
        say(c, "%s: not a game of %s", arg[1], arg[0]);
    else if (frame > NGT_LAST_FRAME)
        say(c, "FRAME: a cartridge's go to %d", NGT_LAST_FRAME);
    else if (!(bios = bios_path ? ngt_bios_file(bios_path) : ngt_find_bios(card, g->path, from, sizeof(from))))
        say(c, "%s", bios_path ? "--bios: not the UniBIOS (uni-bios.rom, 128 KB, or a zip holding it)"
                               : "no UniBIOS (uni-bios.rom or its zip) on the card or beside the game: give --bios "
                                 "FILE, or --get-bios");
    else if (!(copy = ngt_make_memory(g, NULL, NULL, &h, why, sizeof(why))))
        say(c, "%s: %s", g->set, why);
    else
    {
        say(c, "%s: frame %ld, with the UniBIOS of %s", g->set, frame, bios_path ? bios_path : from);
        grab_t *gr = (grab_t *)calloc(1, sizeof(grab_t));
        if (gr)
            gr->frame = (int)frame;
        if (!gr || !ngt_run_attract(copy, bios, (int)frame, 1, (int)frame, grab, gr) || !gr->got)
            say(c, "%s: %s", g->set, "the game does not run");
        else if (ngt_picker_write(card, g, kind, gr->pic, c->out, c->ctx, why, sizeof(why)) < 0)
            say(c, "%s", why);
        else
            status = 0;
        free(gr);
    }
    free(copy);
    free(bios);
    ngt_list_free(&list);
    return status;
}

/* ngotool discs */
static int discs(const cli_t *c, int argc, char **argv)
{
    const char *card = NULL, *outdir = NULL;
    int force = 0, get_bios = 0, only_list = 0;
    ngt_disc_list_t list = {0};
    int nsrc = 0, bad = 0;
    for (int i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        const int more = i + 1 < argc;
        if (!strcmp(a, "--card") && more)
            card = argv[++i];
        else if (!strcmp(a, "--out") && more)
            outdir = argv[++i];
        else if (!strcmp(a, "--list"))
            only_list = 1;
        else if (!strcmp(a, "--force"))
            force = 1;
        else if (!strcmp(a, "--get-bios"))
            get_bios = 1;
        else if (a[0] == '-' && a[1] == '-')
            bad = 1;
        else
            nsrc++;
    }
    if (bad || !nsrc || (!only_list && !card == !outdir) || (card && outdir) || (get_bios && !card))
        return usage(c);
    for (int i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        if (!strcmp(a, "--card") || !strcmp(a, "--out"))
            i++;
        else if (a[0] != '-' || a[1] != '-')
            if (!ngt_disc_scan(a, &list, c->out, c->ctx))
                say(c, "%s: cannot be read", a);
    }
    char dest[NGT_PATH] = "", line[2 * NGT_PATH];
    if (card || outdir)
        ngt_disc_dest(dest, sizeof(dest), card, outdir);
    int status = 0;
    if (only_list)
    {
        static const char *const what[] = {"to copy", "to copy again", "current", "left out"};
        for (int i = 0; i < list.n; i++)
        {
            const ngt_disc_t *d = &list.d[i];
            const int state = dest[0] ? ngt_disc_state(dest, d) : -1;
            char head[64];
            snprintf(head, sizeof(head), "%-9s %2d files %7.1f MB", ngt_disc_form_name[d->form], d->nfiles,
                     d->total / 1048576.0);
            if (state >= 0)
                snprintf(head + strlen(head), sizeof(head) - strlen(head), "  %-13s", what[state]);
            say(c, "%s  %s%s%s", head, d->name, d->problem[0] ? ": " : "", d->problem);
        }
        say(c, "%d discs", list.n);
    }
    else if (ngt_mkdirs(dest) != 0)
    {
        say(c, "%s: cannot be made", dest);
        status = 1;
    }
    else
    {
        ngt_disc_banner(dest, line, sizeof(line));
        say(c, "%s", line);
        if (card)
            card_bios(c, card, get_bios);
        /* room for all of them, or none is copied */
        ngt_disk_t k;
        ngt_need_t need = {0};
        ngt_disk(dest, &k);
        for (int i = 0; i < list.n; i++)
        {
            const int state = ngt_disc_state(dest, &list.d[i]);
            if (state == NGT_MISSING || state == NGT_OLD || (state == NGT_CURRENT && force))
                ngt_need_add(&need, ngt_disc_room(dest, &list.d[i], &k));
        }
        if (!ngt_enough(&need, &k, "disc", line, sizeof(line)))
        {
            say(c, "%s Nothing is copied.", line);
            ngt_disc_list_free(&list);
            return 1;
        }
        int copied = 0, current = 0, failed = 0, skipped = 0;
        for (int i = 0; i < list.n; i++)
        {
            const ngt_disc_t *d = &list.d[i];
            const int state = ngt_disc_state(dest, d);
            if (state == NGT_LEFT_OUT)
            {
                say(c, "%s: left out: %s", d->name, d->problem);
                skipped++;
            }
            else if (state == NGT_CURRENT && !force)
            {
                say(c, "%s: current", d->name);
                current++;
            }
            else if (ngt_disc_copy(dest, d, NULL, NULL, c->out, c->ctx) > 0)
                copied++;
            else
                failed++;
        }
        say(c, "%d copied, %d current, %d failed, %d left out", copied, current, failed, skipped);
        if (card)
        {
            ngt_disc_count(dest, line, sizeof(line));
            if (line[0])
                say(c, "%s", line);
        }
        status = failed ? 1 : 0;
    }
    ngt_disc_list_free(&list);
    return status;
}

static int online(const cli_t *c, int argc, char **argv)
{
    const char *card = NULL, *outdir = NULL;
    int kind = NGT_ONLINE_TITLE, all = 0;
    for (int i = 2; i < argc; i++)
    {
        const char *a = argv[i];
        const int more = i + 1 < argc;
        if (!strcmp(a, "--card") && more)
            card = argv[++i];
        else if (!strcmp(a, "--out") && more)
            outdir = argv[++i];
        else if (!strcmp(a, "--kind") && more)
        {
            if ((kind = kind_of(argv[++i])) < 0)
                return usage(c);
        }
        else if (!strcmp(a, "--all"))
            all = 1;
        else
            return usage(c);
    }
    if (!card == !outdir)
        return usage(c);
    const char *root = card ? card : outdir;
    say(c, "ngoTool %s: %s from libretro-thumbnails (github.com/libretro-thumbnails) for the games in %s", NGT_VERSION,
        ngt_online_kind_plural[kind], root);
    ngt_online_report_t rep;
    char err[512];
    const int r = ngt_pictures_online(root, !card, kind, all, NULL, NULL, &rep, c->out, c->ctx, err, sizeof(err));
    if (r < 0)
        say(c, "failed: %s", err);
    say(c, "%d games: %d written, %d with their picture kept, %d not online, %d failed", rep.games, rep.written,
        rep.kept, rep.none, rep.failed);
    return r < 0 || rep.failed ? 1 : 0;
}

int ngt_cli(int argc, char **argv, void (*out)(void *ctx, const char *line), void *ctx)
{
    const cli_t c = {out, ctx};
    if (argc < 2)
        return usage(&c);
    if (!strcmp(argv[1], "pictures"))
        return pictures(&c, argc, argv);
    if (!strcmp(argv[1], "picture"))
        return picture(&c, argc, argv);
    if (!strcmp(argv[1], "discs"))
        return discs(&c, argc, argv);
    if (!strcmp(argv[1], "online"))
        return online(&c, argc, argv);
    const char *cmd = argv[1], *card = NULL, *outdir = NULL, *sets = NULL;
    int force = 0, get_bios = 0, only_list = !strcmp(cmd, "list");
    if (!only_list && strcmp(cmd, "convert"))
        return usage(&c);
    const char **src = (const char **)calloc((size_t)argc, sizeof(char *));
    int nsrc = 0;
    for (int i = 2; src && i < argc; i++)
    {
        const char *a = argv[i];
        const int more = i + 1 < argc;
        if (!strcmp(a, "--card") && more)
            card = argv[++i];
        else if (!strcmp(a, "--out") && more)
            outdir = argv[++i];
        else if (!strcmp(a, "--sets") && more)
            sets = argv[++i];
        else if (!strcmp(a, "--list"))
            only_list = 1;
        else if (!strcmp(a, "--force"))
            force = 1;
        else if (!strcmp(a, "--get-bios"))
            get_bios = 1;
        else if (a[0] == '-' && a[1] == '-')
        {
            free(src);
            return usage(&c);
        }
        else
            src[nsrc++] = argv[i];
    }
    if (!src || !nsrc || (!only_list && !card == !outdir) || (get_bios && !card))
    {
        free(src);
        return usage(&c);
    }
    ngt_list_t list = {0};
    ngt_gather(src, nsrc, &list, out, ctx);
    const int status = only_list ? (list_games(&c, &list, sets), 0) : convert(&c, &list, card, outdir, sets, force, get_bios);
    ngt_list_free(&list);
    free(src);
    return status;
}
