/*
 * ngoTool's work: see ngt_job.h.
 */
#include "ngt_job.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ngt_plat.h"

const char *const ngt_state_name[] = {"no copy", "old copy", "current", "left out", "copy only"};

static void say(ngt_log_fn log, void *ctx, const char *fmt, ...)
{
    if (!log)
        return;
    char line[2 * NGT_PATH];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    log(ctx, line);
}

/* g into list, unless list has its set: then a source before a copy (a copy
 * is made from the source, which the board would take otherwise), else the
 * lower form */
static void add_game(ngt_list_t *list, const ngt_game_t *g)
{
    for (int j = 0; j < list->n; j++)
        if (!strcasecmp(list->g[j].set, g->set))
        {
            const ngt_game_t *o = &list->g[j];
            if (o->copy_only != g->copy_only ? o->copy_only : g->form < o->form)
                list->g[j] = *g;
            return;
        }
    if (list->n == list->cap)
    {
        const int cap = list->cap ? list->cap * 2 : 256;
        ngt_game_t *more = (ngt_game_t *)realloc(list->g, sizeof(ngt_game_t) * cap);
        if (!more)
            return;
        list->g = more;
        list->cap = cap;
    }
    list->g[list->n++] = *g;
}

/* a folder's lines, under its name (said before the first) */
typedef struct
{
    ngt_log_fn log;
    void *ctx;
    const char *head;
    int said;
} indent_t;

static void indented(void *ctx, const char *line)
{
    indent_t *i = (indent_t *)ctx;
    if (!i->said)
        say(i->log, i->ctx, "%s:", i->head);
    i->said = 1;
    say(i->log, i->ctx, "  %s", line);
}

void ngt_gather(const char *const *src, int nsrc, ngt_list_t *list, ngt_log_fn log, void *ctx)
{
    enum { MAX_ENTRY = 64 };
    ngt_game_t *found = (ngt_game_t *)malloc(sizeof(ngt_game_t) * MAX_ENTRY);
    for (int i = 0; found && i < nsrc; i++)
    {
        char err[256];
        ngt_stat_t st;
        if (ngt_stat(src[i], &st) != 0)
        {
            say(log, ctx, "%s: not there", src[i]);
            continue;
        }
        const int n = ngt_probe(src[i], NULL, found, MAX_ENTRY, err, sizeof(err));
        for (int k = 0; k < n; k++)
            add_game(list, &found[k]);
        if (n || !st.dir)
        {
            if (!n)
                say(log, ctx, "%s: %s", src[i], err[0] ? err : "not a game");
            continue;
        }
        /* a folder of games */
        ngt_list_t one = {0};
        indent_t in = {log, ctx, src[i], 0};
        ngt_scan(src[i], &one, 1, indented, &in);
        for (int k = 0; k < one.n; k++)
            add_game(list, &one.g[k]);
        if (!one.n)
        {
            char line[300];
            snprintf(line, sizeof(line), "no games%s%s", err[0] ? ": " : "", err);
            indented(&in, line);
        }
        ngt_list_free(&one);
    }
    free(found);
}

int ngt_dest_open(ngt_dest_t *d, const char *card, const char *folder, int make)
{
    memset(d, 0, sizeof(*d));
    d->card = card != NULL;
    if (card)
    {
        char roms[NGT_PATH];
        ngt_join(roms, sizeof(roms), card, "roms");
        ngt_join(d->dir, sizeof(d->dir), roms, "neogeo");
    }
    else
        snprintf(d->dir, sizeof(d->dir), "%s", folder);
    ngt_stat_t st;
    if (ngt_stat(d->dir, &st) == 0 ? !st.dir : make && ngt_mkdirs(d->dir) != 0)
        return -1;
    if (card)
        ngt_scan(d->dir, &d->on_card, 1, NULL, NULL);
    return 0;
}

void ngt_dest_close(ngt_dest_t *d)
{
    ngt_list_free(&d->on_card);
}

void ngt_dest_copy(const ngt_dest_t *d, const ngt_game_t *g, char *out, size_t n)
{
    char dir[NGT_PATH], name[32];
    ngt_join(dir, sizeof(dir), d->dir, g->set);
    snprintf(name, sizeof(name), "%s.NGO", g->set);
    ngt_join(out, n, dir, name);
}

int ngt_dest_state(const ngt_dest_t *d, const ngt_game_t *g, char *note, size_t n)
{
    if (note)
        note[0] = 0;
    if (g->copy_only)
        return NGT_ONLY_COPY;
    /* a folder of the set's files on the card: one of the set's name is
     * where the board makes the copy itself, one of another name it lists as
     * a game of its own */
    int left_out = 0;
    for (int k = 0; k < d->on_card.n; k++)
    {
        const ngt_game_t *o = &d->on_card.g[k];
        if (strcasecmp(o->set, g->set) || o->copy_only || o->form > NGT_MAMEDIR)
            continue;
        if (!strcasecmp(o->name, g->set))
        {
            if (note)
                snprintf(note, n, "%s: left out: the card's folder %s holds its files, and the board makes its copy "
                         "there itself", g->set, o->name);
            left_out = 1;
        }
        else if (note && !left_out)
            snprintf(note, n, "%s: the card has its files in %s too, which the board lists as well", g->set, o->name);
    }
    if (left_out)
        return NGT_LEFT_OUT;
    char out[NGT_PATH];
    ngt_stat_t st;
    ngt_dest_copy(d, g, out, sizeof(out));
    if (ngt_current(g, out))
        return NGT_CURRENT;
    return ngt_stat(out, &st) == 0 ? NGT_OLD : NGT_MISSING;
}

/* romset.xml beside g's copy (ngt_names_xml()), unless it holds that
 * already: 1 written, 0 not needed, -1 failed */
static int write_names(const char *dir, const ngt_game_t *g)
{
    char xml[512], path[NGT_PATH], old[512];
    if (!ngt_names_xml(g, xml, sizeof(xml)))
        return 0;
    ngt_join(path, sizeof(path), dir, "romset.xml");
    const size_t n = strlen(xml);
    FILE *f = ngt_fopen(path, "rb");
    if (f)
    {
        const size_t got = fread(old, 1, sizeof(old), f);
        fclose(f);
        if (got == n && !memcmp(old, xml, n))
            return 0;
    }
    f = ngt_fopen(path, "wb");
    const int ok = f && fwrite(xml, 1, n, f) == n;
    if (f && fclose(f) != 0)
        return -1;
    return ok ? 1 : -1;
}

void ngt_disk(const char *path, ngt_disk_t *k)
{
    char p[NGT_PATH + 1];
    ngt_stat_t st;
    snprintf(p, NGT_PATH, "%s", path);
    while (ngt_stat(p, &st) != 0)
    {
        /* the folder above */
        char *s = strrchr(p, '/'), *b = strrchr(p, NGT_SEP);
        if (b > s)
            s = b;
        if (!s || s == p)
        {
            snprintf(p, sizeof(p), "%s", s ? "/" : ".");
            break;
        }
        if (s[-1] == ':') /* a drive */
        {
            s[1] = 0;
            break;
        }
        *s = 0;
    }
    k->free = ngt_free_space(p);
    k->cluster = ngt_cluster(p);
}

int64_t ngt_on_disk(const ngt_disk_t *k, uint64_t size)
{
    return (int64_t)((size + k->cluster - 1) / k->cluster * k->cluster);
}

int64_t ngt_game_room(const ngt_dest_t *d, const ngt_game_t *g, const ngt_disk_t *k)
{
    char dir[NGT_PATH], path[NGT_PATH], xml[512];
    ngo_header_t h;
    ngt_stat_t st;
    ngo_layout(&h, g->set, g->size, g->stamp);
    int64_t room = ngt_on_disk(k, h.total);
    ngt_join(dir, sizeof(dir), d->dir, g->set);
    if (ngt_stat(dir, &st) != 0)
        room += k->cluster;
    ngt_dest_copy(d, g, path, sizeof(path));
    if (ngt_stat(path, &st) == 0 && !st.dir)
        room -= ngt_on_disk(k, st.size);
    ngt_join(path, sizeof(path), dir, "romset.xml");
    if (ngt_names_xml(g, xml, sizeof(xml)) && ngt_stat(path, &st) != 0)
        room += k->cluster;
    return room;
}

void ngt_need_add(ngt_need_t *s, int64_t room)
{
    s->now += room;
    if (s->now > s->most)
        s->most = s->now;
    s->n++;
}

uint64_t ngt_need_total(const ngt_need_t *s, const ngt_disk_t *k)
{
    return (uint64_t)s->most + 2 * k->cluster + (1u << 20);
}

int ngt_enough(const ngt_need_t *s, const ngt_disk_t *k, const char *what, char *line, size_t n)
{
    const uint64_t need = ngt_need_total(s, k);
    line[0] = 0;
    if (s->most <= 0 || k->free == UINT64_MAX || k->free >= need)
        return 1; /* also when they only replace files as large */
    char these[64];
    if (s->n > 1)
        snprintf(these, sizeof(these), "these %d %ss", s->n, what);
    else
        snprintf(these, sizeof(these), "this %s", what);
    snprintf(line, n, "Not enough free space for %s: %u MB needed, %u MB free.", these,
             (unsigned)((need + (1u << 20) - 1) >> 20), (unsigned)(k->free >> 20));
    return 0;
}

int ngt_make_copy(const ngt_dest_t *d, const ngt_game_t *g, int (*progress)(void *ctx, uint32_t done, uint32_t total),
                  void *pctx, ngt_log_fn log, void *ctx)
{
    char dir[NGT_PATH], out[NGT_PATH];
    ngt_join(dir, sizeof(dir), d->dir, g->set);
    ngt_dest_copy(d, g, out, sizeof(out));
    if (ngt_mkdirs(dir) != 0)
    {
        say(log, ctx, "%s: failed: %s cannot be made", g->set, dir);
        return 0;
    }
    char why[256];
    ngo_header_t h;
    const double t0 = ngt_now();
    const char *err = ngt_make(g, out, progress, pctx, &h, why, sizeof(why));
    if (err == NGT_STOPPED)
    {
        say(log, ctx, "%s: stopped", g->set);
        return -1;
    }
    if (err)
    {
        say(log, ctx, "%s: failed: %s (%s)", g->set, err, g->path);
        return 0;
    }
    say(log, ctx, "%s: made from %s, %u KB, data CRC %08x, %.1f s", g->set, g->name, h.total >> 10, h.data_crc,
        ngt_now() - t0);
    const int names = write_names(dir, g);
    if (names > 0)
        say(log, ctx, "%s: romset.xml beside it, with the title %s", g->set, g->title);
    else if (names < 0)
        say(log, ctx, "%s: its romset.xml cannot be written: the board lists it as %s", g->set, g->set);
    const int pieces = ngt_extents(out);
    if (pieces > NGT_MAX_PIECES)
        say(log, ctx,
            "%s: the copy lies in %d pieces on the disk: the board may not read it while the game plays (empty or "
            "format the card, then convert again)",
            g->set, pieces);
    return 1;
}

void ngt_dest_count(const ngt_dest_t *d, char *note, size_t n)
{
    note[0] = 0;
    if (!d->card)
        return;
    ngt_list_t after = {0};
    ngt_scan(d->dir, &after, 0, NULL, NULL);
    if (after.n > NGT_MAX_GAMES)
        snprintf(note, n, "the card holds %d games: the board lists %d of them", after.n, NGT_MAX_GAMES);
    ngt_list_free(&after);
}

void ngt_banner(const ngt_dest_t *d, char *line, size_t n)
{
    snprintf(line, n, "ngoTool %s: copies of NGO layout %u, for picoNeoGeo v0.1 and later, into %s", NGT_VERSION,
             NGO_LAYOUT, d->dir);
}
