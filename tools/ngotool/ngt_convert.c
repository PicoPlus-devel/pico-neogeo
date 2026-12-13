/*
 * ngoTool's converter: see ngt_convert.h. The rules are the board's
 * (main.cpp probeEntry(), probeGame(), probeNeo(), probeZip(), probeMame(),
 * ngoRead()); where a rule changes there, it changes here too.
 */
#include "ngt_convert.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "ng.h"
#include "ng_games.h"
#include "ngmame.h"
#include "miniz.h"
#include "ngt_plat.h"

const char *const ngt_form_name[NGT_FORMS] = {"Darksoft folder", "MAME folder", ".neo file", "MAME zip"};

#define MAKE_BUFFER (256u * 1024u) /* ngo_make()'s pieces */

/* --- Names and paths ------------------------------------------------------------ */

static int is_sep(char c)
{
    return c == '/' || c == NGT_SEP;
}

void ngt_join(char *out, size_t n, const char *path, const char *name)
{
    const size_t l = strlen(path);
    if (l && is_sep(path[l - 1]))
        snprintf(out, n, "%s%s", path, name);
    else
        snprintf(out, n, "%s%c%s", path, NGT_SEP, name);
}

/* the last part of path, without separators after it */
static void base_name(const char *path, char *out, size_t n)
{
    const char *e = path + strlen(path);
    while (e > path && is_sep(e[-1]))
        e--;
    const char *b = e;
    while (b > path && !is_sep(b[-1]))
        b--;
    snprintf(out, n, "%.*s", (int)(e - b), b);
}

/* the folder path is in ("." when none) */
static void dir_name(const char *path, char *out, size_t n)
{
    const char *e = path + strlen(path);
    while (e > path && is_sep(e[-1]))
        e--;
    while (e > path && !is_sep(e[-1]))
        e--;
    while (e > path + 1 && is_sep(e[-1]))
        e--;
    if (e == path)
        snprintf(out, n, ".");
    else
        snprintf(out, n, "%.*s", (int)(e - path), path);
}

static int ends_with(const char *s, const char *tail)
{
    const size_t a = strlen(s), b = strlen(tail);
    return a >= b && !strcasecmp(s + a - b, tail);
}

/* main.cpp hasWord(): word anywhere in name, case ignored */
static int has_word(const char *name, const char *word)
{
    const size_t n = strlen(word);
    for (const char *p = name; strlen(p) >= n; p++)
        if (!strncasecmp(p, word, n))
            return 1;
    return 0;
}

/* a name as MAME names its sets: letters, digits and _, 15 at most (the
 * copy's header holds 15) */
static int set_like_name(const char *s)
{
    size_t n = 0;
    for (; s[n]; n++)
        if (!isalnum((unsigned char)s[n]) && s[n] != '_')
            return 0;
    return n && n <= 15;
}

int ngt_find_set(const char *name)
{
    for (int i = 0; i < NG_GAME_COUNT; i++)
        if (!strcasecmp(name, ng_games[i].name))
            return i;
    for (int i = 0; i < NG_ALIAS_COUNT; i++)
        if (!strcasecmp(name, ng_game_aliases[i].folder))
            return ng_game_aliases[i].game;
    return -1;
}

/* the sizes as the machine takes them (main.cpp sizesOk()) */
const char *ngt_machine(const char *set)
{
    const int g = ngt_find_set(set);
    return g >= 0 ? ng_machine_names[ng_games[g].machine] : NULL;
}

/* name added to names[] unless there (case ignored) */
static void add_name(char (*names)[16], int max, int *n, const char *name)
{
    for (int i = 0; i < *n; i++)
        if (!strcasecmp(names[i], name))
            return;
    if (*n < max)
        snprintf(names[(*n)++], 16, "%s", name);
}

int ngt_picture_names(int id, const char *set, int clones, char (*names)[16], int max, int *own)
{
    int n = 0;
    add_name(names, max, &n, set);
    if (id >= 0 && id < NG_GAME_COUNT)
    {
        add_name(names, max, &n, ng_games[id].name);
        for (int a = 0; a < NG_ALIAS_COUNT; a++)
            if (ng_game_aliases[a].game == id)
                add_name(names, max, &n, ng_game_aliases[a].folder);
    }
    *own = n;
    for (int c = 0; clones && id >= 0 && c < NG_GAME_COUNT; c++)
        if (ng_games[c].parent == id)
        {
            add_name(names, max, &n, ng_games[c].name);
            for (int a = 0; a < NG_ALIAS_COUNT; a++)
                if (ng_game_aliases[a].game == c)
                    add_name(names, max, &n, ng_game_aliases[a].folder);
        }
    return n;
}

static int sizes_ok(const uint32_t *size)
{
    return size[NGO_P] >= 0x10000 && !(size[NGO_P] & 0xffff) && size[NGO_M1] >= 0x10000 &&
           !(size[NGO_M1] & (size[NGO_M1] - 1)) && size[NGO_C] >= 0x80 && size[NGO_S] && size[NGO_VA];
}

/* MAME's title to its other names (" / "), year and maker (main.cpp
 * gameNames()); a set the table lacks shows its name until its source gives
 * more */
static void table_names(ngt_game_t *g)
{
    if (g->id < 0)
    {
        snprintf(g->title, sizeof(g->title), "%.63s", g->set[0] ? g->set : g->name);
        g->year[0] = g->maker[0] = 0;
        return;
    }
    const ng_game_t *e = &ng_games[g->id];
    const char *alt = strstr(e->title, " / ");
    snprintf(g->title, sizeof(g->title), "%.*s", alt ? (int)(alt - e->title) : (int)strlen(e->title), e->title);
    if (e->year)
        snprintf(g->year, sizeof(g->year), "%u", (unsigned)e->year);
    else
        g->year[0] = 0;
    snprintf(g->maker, sizeof(g->maker), "%s", e->maker);
}

/* the copy's name: MAME's for a set the table knows, else the source's;
 * "" when that does not fit the copy's header (15 letters) */
static void name_set(ngt_game_t *g, const char *source_name)
{
    const char *n = g->id >= 0 ? ng_games[g->id].name : source_name;
    if (strlen(n) < sizeof(g->set))
        snprintf(g->set, sizeof(g->set), "%s", n);
    else
        g->set[0] = 0;
}

/* a small text file whole, NUL-terminated (malloc'd), or NULL */
static char *read_text(const char *path, uint32_t max)
{
    ngt_stat_t st;
    if (ngt_stat(path, &st) != 0 || st.dir || st.size > max)
        return NULL;
    FILE *f = ngt_fopen(path, "rb");
    if (!f)
        return NULL;
    char *t = (char *)malloc((size_t)st.size + 1);
    if (t && fread(t, 1, (size_t)st.size, f) != (size_t)st.size)
    {
        free(t);
        t = NULL;
    }
    fclose(f);
    if (t)
        t[st.size] = 0;
    return t;
}

static int fail(char *err, size_t errlen, const char *fmt, const char *a)
{
    if (err && errlen)
        snprintf(err, errlen, fmt, a);
    return 0;
}

/* --- A folder's files ----------------------------------------------------------- */

/* main.cpp FolderFiles: one pass over a folder. The names as the disk has
 * them (the card's FAT ignores case, a PC's disk may not). */
typedef struct
{
    uint32_t size[NGO_REGIONS], stamp[NGO_REGIONS]; /* Darksoft's files, 0: not there */
    char file[NGO_REGIONS][16];
    uint32_t p1_size, p1_stamp; /* prom1 */
    char p1_file[16];
    int romset_xml; /* its own romset.xml */
    char romset_file[16];
    int ngo;    /* the copy, <folder>.NGO */
    int others; /* the files that are not the copy nor romset.xml */
} folder_files_t;

static int list_folder(const char *dir, const char *folder, folder_files_t *ff)
{
    memset(ff, 0, sizeof(*ff));
    char copy[96];
    snprintf(copy, sizeof(copy), "%s.NGO", folder);
    char **names = ngt_list(dir);
    if (!names)
        return 0;
    for (char **p = names; *p; p++)
    {
        char path[NGT_PATH];
        ngt_stat_t st;
        ngt_join(path, sizeof(path), dir, *p);
        if (ngt_stat(path, &st) != 0 || st.dir)
            continue;
        if (!strcasecmp(*p, copy))
        {
            ff->ngo = 1;
            continue;
        }
        if (!strcasecmp(*p, "romset.xml"))
        {
            ff->romset_xml = 1;
            snprintf(ff->romset_file, sizeof(ff->romset_file), "%s", *p);
            continue; /* its names, not one of its files */
        }
        ff->others++;
        if (st.size > UINT32_MAX)
            continue;
        for (int r = 0; r < NGO_REGIONS; r++)
            if (!strcasecmp(*p, ngo_source[r]))
            {
                ff->size[r] = (uint32_t)st.size;
                ff->stamp[r] = st.stamp;
                snprintf(ff->file[r], sizeof(ff->file[r]), "%s", *p);
            }
        if (!strcasecmp(*p, NGO_PROM1))
        {
            ff->p1_size = (uint32_t)st.size;
            ff->p1_stamp = st.stamp;
            snprintf(ff->p1_file, sizeof(ff->p1_file), "%s", *p);
        }
    }
    ngt_free_list(names);
    return 1;
}

/* a file of folder dir by its name, case ignored: its path */
static int find_in(const char *dir, const char *name, char *path, size_t n)
{
    char **names = ngt_list(dir);
    int found = 0;
    for (char **p = names; p && *p && !found; p++)
        if (!strcasecmp(*p, name))
        {
            ngt_join(path, n, dir, *p);
            found = 1;
        }
    ngt_free_list(names);
    return found;
}

/* --- Darksoft's folders ----------------------------------------------------------- */

/* main.cpp darksoftSplit(): V-B in vroma0 by the table, the folder's own
 * romset.xml or MiSTer's romsets.xml beside the folder; a folder the table
 * does not know takes its title, year and maker from either */
static void darksoft_split(ngt_game_t *g, const folder_files_t *ff)
{
    ngo_romset_t own, list;
    int has_own = 0, has_list = 0;
    char path[NGT_PATH];
    if (ff->romset_xml)
    {
        ngt_join(path, sizeof(path), g->path, ff->romset_file);
        char *x = read_text(path, 64 * 1024);
        has_own = x && ngo_romset(x, NULL, &own);
        free(x);
    }
    if (g->id < 0 && !has_own)
    {
        char root[NGT_PATH];
        dir_name(g->path, root, sizeof(root));
        if (find_in(root, "romsets.xml", path, sizeof(path)))
        {
            char *x = read_text(path, 4u << 20);
            has_list = x && ngo_romset(x, g->name, &list);
            free(x);
        }
    }
    const uint32_t kb = g->id >= 0 ? ng_games[g->id].vb_kb : 0;
    if ((g->vb_split = ngo_vb_split(g->size, kb, has_own ? &own : NULL, has_list ? &list : NULL)) != 0)
        g->stamp[NGO_VB] = g->stamp[NGO_VA];
    const ngo_romset_t *rs = has_own ? &own : has_list ? &list : NULL;
    if (g->id < 0 && rs && rs->title[0])
    {
        snprintf(g->title, sizeof(g->title), "%s", rs->title);
        snprintf(g->year, sizeof(g->year), "%s", rs->year);
        snprintf(g->maker, sizeof(g->maker), "%s", rs->maker);
    }
}

/* main.cpp probeGame(): Darksoft's files all there, the sizes as the
 * machine takes them */
static int probe_darksoft(ngt_game_t *g, const folder_files_t *ff)
{
    int ok = 1;
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        g->size[r] = ff->size[r];
        g->stamp[r] = ff->size[r] ? ff->stamp[r] : 0;
        if (!ff->size[r] && r != NGO_VB)
            ok = 0;
    }
    /* the program's rest in prom1, after prom (Darksoft's SMA and PVC games) */
    const int prot = g->id >= 0 ? ng_protection(ng_machine_names[ng_games[g->id].machine]) : NG_PROT_NONE;
    if (ok && prot >= NG_PROT_SMA_KOF99 && ff->p1_size)
    {
        g->p1_ofs = g->size[NGO_P];
        g->size[NGO_P] += ff->p1_size;
        g->stamp[NGO_P] ^= ff->p1_stamp;
    }
    if (ok && !g->size[NGO_VB])
        darksoft_split(g, ff);
    return ok && sizes_ok(g->size);
}

/* main.cpp probeNgo(): a folder with only the copy, its header whole and of
 * the folder's name; a set the table does not know takes its title, year
 * and maker from the folder's romset.xml (ngt_names_xml()) */
static int probe_copy(ngt_game_t *g, const folder_files_t *ff)
{
    char path[NGT_PATH], copy[96];
    snprintf(copy, sizeof(copy), "%s.NGO", g->name);
    ngo_header_t h;
    if (!find_in(g->path, copy, path, sizeof(path)) || !ngt_read_header(path, &h) || strcasecmp(h.set, g->name))
        return 0;
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        g->size[r] = h.size[r];
        g->stamp[r] = h.src_stamp[r];
    }
    snprintf(g->set, sizeof(g->set), "%s", h.set);
    g->copy_only = 1;
    ngo_romset_t rs;
    char *x = NULL;
    if (g->id < 0 && ff->romset_xml)
    {
        ngt_join(path, sizeof(path), g->path, ff->romset_file);
        x = read_text(path, 64 * 1024);
    }
    if (x && ngo_romset(x, NULL, &rs) && rs.title[0])
    {
        snprintf(g->title, sizeof(g->title), "%s", rs.title);
        snprintf(g->year, sizeof(g->year), "%s", rs.year);
        snprintf(g->maker, sizeof(g->maker), "%s", rs.maker);
    }
    free(x);
    return sizes_ok(g->size);
}

/* a value for romset.xml: the board's reader takes it to the next '"' and
 * the tag to the next '>' */
static void xml_value(char *out, size_t n, const char *v)
{
    size_t k = 0;
    for (; *v && k + 1 < n; v++)
        out[k++] = *v == '"' ? '\'' : (*v == '<' || *v == '>') ? '-' : *v;
    out[k] = 0;
}

int ngt_names_xml(const ngt_game_t *g, char *xml, size_t n)
{
    if (g->id >= 0 || !g->set[0] || !g->title[0] || !strcmp(g->title, g->set))
        return 0;
    char title[64], maker[48], year[8];
    xml_value(title, sizeof(title), g->title);
    xml_value(maker, sizeof(maker), g->maker);
    xml_value(year, sizeof(year), g->year);
    snprintf(xml, n,
             "<romsets>\n"
             "  <!-- ngoTool: the title, maker and year picoNeoGeo shows for the copy beside it -->\n"
             "  <romset name=\"%s\" altname=\"%s\" publisher=\"%s\" year=\"%s\" />\n"
             "</romsets>\n",
             g->set, title, maker, year);
    return 1;
}

/* --- MAME's sets (ngmame.h) ----------------------------------------------------- */

#define FS_HANDLES 16

typedef struct
{
    FILE *f[FS_HANDLES];
} fs_ctx_t;

static int fs_open(void *ctx, const char *path, uint32_t *size, uint32_t *stamp)
{
    fs_ctx_t *c = (fs_ctx_t *)ctx;
    ngt_stat_t st;
    if (ngt_stat(path, &st) != 0 || st.dir || st.size > UINT32_MAX)
        return -1;
    for (int i = 0; i < FS_HANDLES; i++)
        if (!c->f[i])
        {
            if (!(c->f[i] = ngt_fopen(path, "rb")))
                return -1;
            *size = (uint32_t)st.size;
            *stamp = st.stamp;
            return i;
        }
    return -1;
}

static int fs_read(void *ctx, int h, uint32_t ofs, void *buf, uint32_t n)
{
    FILE *f = ((fs_ctx_t *)ctx)->f[h];
    return ngt_seek(f, ofs) == 0 && fread(buf, 1, n, f) == n;
}

static void fs_close(void *ctx, int h)
{
    fs_ctx_t *c = (fs_ctx_t *)ctx;
    fclose(c->f[h]);
    c->f[h] = NULL;
}

static int fs_list(void *ctx, const char *dir, void (*each)(void *, const char *, uint32_t, uint32_t), void *arg)
{
    (void)ctx;
    char **names = ngt_list(dir);
    if (!names)
        return 0;
    for (char **p = names; *p; p++)
    {
        char path[NGT_PATH];
        ngt_stat_t st;
        ngt_join(path, sizeof(path), dir, *p);
        if (ngt_stat(path, &st) == 0 && !st.dir && st.size <= UINT32_MAX)
            each(arg, *p, (uint32_t)st.size, st.stamp);
    }
    ngt_free_list(names);
    return 1;
}

static void *fs_alloc(uint32_t n)
{
    return malloc(n);
}

static void fs_free(void *p)
{
    free(p);
}

/* g's set opened (ngm_open()), with its own fs context (freed with
 * mame_close()) */
static ngm_t *mame_open(const ngt_game_t *g, int probe, char *err, size_t errlen, fs_ctx_t **ctx)
{
    const char *where[4];
    int n = 0;
    for (int i = 0; i < 4; i++)
        if (g->where[i][0])
            where[n++] = g->where[i];
    *ctx = (fs_ctx_t *)calloc(1, sizeof(fs_ctx_t));
    if (!*ctx)
    {
        fail(err, errlen, "%s", "out of memory");
        return NULL;
    }
    const ngm_fs_t fs = {*ctx, fs_open, fs_read, fs_close, fs_list, fs_alloc, fs_free};
    const int count = g->id >= 0 ? ng_games[g->id].mame_count : 0;
    /* as main.cpp mameOpen(), but an encrypted set (no steps in the table)
     * is refused by name instead of read by its files' usual names */
    const int kind = g->id < 0                                ? NG_MAME_NONE
                     : count                                  ? ng_games[g->id].mame
                     : ng_games[g->id].mame == NG_MAME_LATER ? NG_MAME_LATER
                                                              : NG_MAME_NONE;
    ngm_t *m = ngm_open(&fs, count ? ng_games[g->id].mame_first : 0, count, kind, where, n, probe, err,
                        (uint32_t)errlen);
    if (!m)
    {
        free(*ctx);
        *ctx = NULL;
    }
    return m;
}

static void mame_close(ngm_t *m, fs_ctx_t *ctx)
{
    if (m)
        ngm_close(m);
    free(ctx);
}

/* main.cpp mameWhere(): the set's zip or folder, then its parent's zip or
 * folder beside it */
static void mame_where(ngt_game_t *g, const ngt_opts_t *o)
{
    memset(g->where, 0, sizeof(g->where));
    snprintf(g->where[0], sizeof(g->where[0]), "%s", g->path);
    for (int i = 0; o && i < o->nextra && i < 2; i++) /* hosttest/ng_host's --mame-parent */
        snprintf(g->where[2 + i], sizeof(g->where[2 + i]), "%s", o->extra[i]);
    if (g->id < 0 || ng_games[g->id].parent < 0)
        return;
    const char *pn = ng_games[ng_games[g->id].parent].name;
    char root[NGT_PATH], name[96], path[NGT_PATH];
    dir_name(g->path, root, sizeof(root));
    char **names = ngt_list(root);
    for (int dir = 0; dir < 2 && !g->where[1][0]; dir++)
    {
        snprintf(name, sizeof(name), dir ? "%s" : "%s.zip", pn);
        for (char **p = names; p && *p; p++)
        {
            ngt_stat_t st;
            ngt_join(path, sizeof(path), root, *p);
            if (!strcasecmp(*p, name) && strcmp(path, g->path) && ngt_stat(path, &st) == 0 && !st.dir == !dir)
            {
                snprintf(g->where[1], sizeof(g->where[1]), "%s", path);
                break;
            }
        }
    }
    ngt_free_list(names);
}

/* main.cpp probeMame(): its files all there, its sizes as the machine takes
 * them. A set the table does not have takes its name from its neogeo.xml,
 * and the title, year and maker as well, else its folder's or zip's name.
 * keep: the set left open there (with its context), when it is one. */
static int probe_mame(ngt_game_t *g, const ngt_opts_t *o, char *err, size_t errlen, ngm_t **keep, fs_ctx_t **keep_ctx)
{
    mame_where(g, o);
    fs_ctx_t *ctx = NULL;
    ngm_t *m = mame_open(g, 1, err, errlen, &ctx);
    if (!m)
        return 0;
    ngm_sizes(m, g->size, g->stamp);
    /* the name the copy would take: its neogeo.xml's, else the folder's or
     * the zip's (set already, "" for a zip not named as a set) */
    const char *named = g->form == NGT_MAMEDIR ? g->name : g->set;
    if (g->id < 0 && ngm_name(m)[0])
    {
        named = ngm_name(m);
        g->id = ngt_find_set(named);
        name_set(g, named);
    }
    table_names(g);
    if (g->id < 0 && ngm_title(m)[0])
    {
        const char *alt = strstr(ngm_title(m), " / ");
        snprintf(g->title, sizeof(g->title), "%.*s", alt ? (int)(alt - ngm_title(m)) : (int)strlen(ngm_title(m)),
                 ngm_title(m));
        snprintf(g->year, sizeof(g->year), "%s", ngm_year(m));
        snprintf(g->maker, sizeof(g->maker), "%s", ngm_maker(m));
    }
    int ok = 1;
    if (!g->set[0] && named[0] && strlen(named) >= sizeof(g->set))
        ok = fail(err, errlen, "the set's name %s is too long (15 letters at most)", named);
    else if (!g->set[0])
        ok = fail(err, errlen, "%s", "no set name: name it after its set (letters, digits and _, 15 at most)");
    else if (!sizes_ok(g->size))
        ok = fail(err, errlen, "%s", "too large for this board");
    if (ok && keep)
    {
        *keep = m;
        *keep_ctx = ctx;
    }
    else
        mame_close(m, ctx);
    return ok;
}

/* main.cpp probeZip(): the games a zip holds - a MAME set, known by the
 * zip's name, its neogeo.xml or its files' names, and in a merged set's zip
 * its clones too. neogeo.zip and the BIOS zips are not games. */
static int probe_zip(const char *path, const char *name, const ngt_opts_t *o, ngt_game_t *g, int max, char *err,
                     size_t errlen)
{
    const size_t len = strlen(name);
    if (!ends_with(name, ".zip") || len < 5 || !strcasecmp(name, "neogeo.zip") || has_word(name, "bios"))
        return 0;
    if (len >= sizeof(g->name))
        return fail(err, errlen, "%s", "the name is too long");
    ngt_game_t *z = &g[0];
    memset(z, 0, sizeof(*z));
    z->form = NGT_ZIP;
    snprintf(z->name, sizeof(z->name), "%.79s", name);
    snprintf(z->path, sizeof(z->path), "%s", path);
    char stem[96];
    snprintf(stem, sizeof(stem), "%.*s", (int)(len - 4), name);
    if (o && o->set)
        snprintf(stem, sizeof(stem), "%s", o->set);
    z->id = len - 4 < 24 || (o && o->set) ? ngt_find_set(stem) : -1;
    if (z->id >= 0)
        name_set(z, stem);
    else if (set_like_name(stem))
    {
        for (char *c = stem; *c; c++) /* a homebrew zip's name (its neogeo.xml's wins) */
            *c = (char)tolower((unsigned char)*c);
        snprintf(z->set, sizeof(z->set), "%.15s", stem);
    }
    ngm_t *m = NULL;
    fs_ctx_t *ctx = NULL;
    if (!probe_mame(z, o, err, errlen, &m, &ctx))
        return 0;
    int n = 1;
    /* a merged zip: the clones it holds */
    const int parent = z->id;
    for (int c = 0; !(o && o->set) && parent >= 0 && c < NG_GAME_COUNT && n < max; c++)
    {
        const ng_game_t *e = &ng_games[c];
        if (e->parent != parent || !e->mame_count || !ngm_holds(m, e->mame_first, e->mame_count))
            continue;
        ngt_game_t *k = &g[n];
        memset(k, 0, sizeof(*k));
        k->form = NGT_ZIP;
        k->id = c;
        snprintf(k->name, sizeof(k->name), "%.79s", name);
        snprintf(k->path, sizeof(k->path), "%s", path);
        name_set(k, e->name);
        char kerr[128];
        if (probe_mame(k, NULL, kerr, sizeof(kerr), NULL, NULL))
            n++;
    }
    mame_close(m, ctx);
    return n;
}

/* --- .neo files --------------------------------------------------------------------- */

/* main.cpp probeNeo(): its header (a Neo Geo CD's .neo is not a cartridge),
 * its set's name from its own name, the sizes as the machine takes them.
 * MAME's table names the game; one it does not know shows the header's
 * name. */
static int probe_neo(const char *path, const char *name, ngt_game_t *g, char *err, size_t errlen)
{
    memset(g, 0, sizeof(*g));
    if (strlen(name) >= sizeof(g->name))
        return fail(err, errlen, "%s", "the name is too long");
    char set[16];
    neo_set_name(name, set, sizeof(set));
    if (!set[0])
        return fail(err, errlen, "%s", "no set name: name it \"<title> (<set>).neo\" (15 letters at most)");
    ngt_stat_t st;
    uint8_t hdr[128];
    neo_info_t info;
    FILE *f = ngt_fopen(path, "rb");
    const int ok = f && ngt_stat(path, &st) == 0 && st.size <= UINT32_MAX && fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
                   neo_parse(hdr, (uint32_t)st.size, &info);
    if (f)
        fclose(f);
    if (!ok)
        return fail(err, errlen, "%s", "not a cartridge's .neo file");
    g->form = NGT_NEO;
    snprintf(g->name, sizeof(g->name), "%.79s", name);
    snprintf(g->path, sizeof(g->path), "%s", path);
    g->id = ngt_find_set(set);
    name_set(g, set);
    for (int r = 0; r < NGO_REGIONS; r++)
    {
        g->size[r] = info.size[r];
        g->neo_ofs[r] = info.ofs[r];
        g->stamp[r] = info.size[r] ? st.stamp : 0;
    }
    table_names(g);
    if (g->id < 0 && info.name[0])
    {
        snprintf(g->title, sizeof(g->title), "%s", info.name);
        snprintf(g->year, sizeof(g->year), "%u", (unsigned)info.year);
        snprintf(g->maker, sizeof(g->maker), "%s", info.maker);
    }
    if (g->id >= 0 && g->size[NGO_P] >= NGM_PATCH_BYTES && ngm_patch_needed(ng_games[g->id].mame))
        g->patch_kind = ng_games[g->id].mame;
    return sizes_ok(g->size) ? 1 : fail(err, errlen, "%s", "too large for this board");
}

/* --- An entry ----------------------------------------------------------------------- */

int ngt_probe(const char *path, const ngt_opts_t *o, ngt_game_t *g, int max, char *err, size_t errlen)
{
    char name[NGT_PATH];
    ngt_stat_t st;
    err[0] = 0;
    if (max < 1)
        return 0;
    base_name(path, name, sizeof(name));
    if (ngt_stat(path, &st) != 0)
        return fail(err, errlen, "%s", "not there");
    if (!st.dir)
    {
        if (ends_with(name, ".neo"))
            return probe_neo(path, name, g, err, errlen);
        return probe_zip(path, name, o, g, max, err, errlen);
    }
    /* "menu": the Darksoft cartridge's own menu, not a game */
    if (!strcasecmp(name, "menu"))
        return 0;
    if (strlen(name) >= 24)
        return fail(err, errlen, "%s", "the name is too long (23 letters at most)");
    memset(g, 0, sizeof(*g));
    snprintf(g->name, sizeof(g->name), "%.79s", name);
    snprintf(g->path, sizeof(g->path), "%s", path);
    g->id = (o && o->set) ? ngt_find_set(o->set) : ngt_find_set(name);
    name_set(g, (o && o->set) ? o->set : name);
    table_names(g);
    folder_files_t ff;
    const int listed = list_folder(path, name, &ff);
    if (listed && !(o && o->set) && probe_darksoft(g, &ff))
    {
        g->form = NGT_DARKSOFT;
        if (!g->set[0])
            return fail(err, errlen, "the folder's name %s is too long for the copy (15 letters at most)", name);
        return 1;
    }
    /* MAME's files unpacked (not when there is nothing but the copy), or
     * only the copy */
    char merr[160] = "no files";
    g->form = NGT_MAMEDIR;
    g->vb_split = g->p1_ofs = 0;
    if ((!listed || ff.others) && probe_mame(g, o, merr, sizeof(merr), NULL, NULL))
        return 1;
    g->form = NGT_DARKSOFT;
    if ((!listed || ff.ngo) && probe_copy(g, &ff))
        return 1;
    snprintf(err, errlen, "neither Darksoft's files nor a MAME set (%s)", merr);
    return 0;
}

/* --- Making the copy ------------------------------------------------------------- */

typedef struct
{
    const ngt_game_t *g;
    folder_files_t ff; /* Darksoft: the files' names */
    FILE *src, *out;
    uint8_t *mem;   /* the copy in memory, in place of out */
    int src_key;    /* the file src is open for, -1: none */
    uint8_t *pfix;  /* a .neo's program's first NGM_PATCH_BYTES, patched, once read */
    ngm_t *mame;    /* a MAME set's files, else NULL */
    int (*progress)(void *, uint32_t, uint32_t);
    void *ctx;
    int stopped;    /* progress asked to stop: every read fails */
} make_t;

static int read_src(make_t *m, int key, const char *path, uint64_t ofs, void *buf, uint32_t n)
{
    if (m->src_key != key)
    {
        if (m->src)
            fclose(m->src);
        m->src_key = -1;
        if (!(m->src = ngt_fopen(path, "rb")))
            return 0;
        m->src_key = key;
    }
    return ngt_seek(m->src, ofs) == 0 && fread(buf, 1, n, m->src) == n;
}

/* main.cpp ngoReadFile() */
static int make_read_file(make_t *m, int r, uint32_t ofs, void *buf, uint32_t n)
{
    const ngt_game_t *g = m->g;
    if (g->form == NGT_NEO)
    {
        if (!read_src(m, 0, g->path, (uint64_t)g->neo_ofs[r] + ofs, buf, n))
            return 0;
        if (r == NGO_C)
            neo_c_order((uint8_t *)buf, n); /* into Darksoft's order, which the packing takes */
        return 1;
    }
    if (r == NGO_VB && g->vb_split)
    {
        r = NGO_VA; /* V-B in vroma0, after V-A */
        ofs += g->vb_split;
    }
    if (r == NGO_P && g->p1_ofs && ofs < g->p1_ofs && ofs + n > g->p1_ofs)
    {
        const uint32_t k = g->p1_ofs - ofs; /* across prom's end */
        return make_read_file(m, r, ofs, buf, k) && make_read_file(m, r, ofs + k, (uint8_t *)buf + k, n - k);
    }
    const int p1 = r == NGO_P && g->p1_ofs && ofs >= g->p1_ofs;
    if (p1)
        ofs -= g->p1_ofs;
    char path[NGT_PATH];
    ngt_join(path, sizeof(path), g->path, p1 ? m->ff.p1_file : m->ff.file[r]);
    return read_src(m, p1 ? NGO_REGIONS : r, path, ofs, buf, n);
}

/* main.cpp ngoRead(): a .neo's program patched in its first MB */
static int make_read(void *ctx, int r, uint32_t ofs, void *buf, uint32_t n)
{
    make_t *m = (make_t *)ctx;
    if (m->stopped)
        return 0;
    if (m->mame)
        return ngm_read(m->mame, r, ofs, buf, n);
    if (!m->g->patch_kind || r != NGO_P || ofs >= NGM_PATCH_BYTES)
        return make_read_file(m, r, ofs, buf, n);
    if (!m->pfix)
    {
        if (!(m->pfix = (uint8_t *)malloc(NGM_PATCH_BYTES)) || !make_read_file(m, NGO_P, 0, m->pfix, NGM_PATCH_BYTES))
            return 0;
        ngm_patch_program(m->g->patch_kind, m->pfix);
    }
    const uint32_t k = n < NGM_PATCH_BYTES - ofs ? n : NGM_PATCH_BYTES - ofs;
    memcpy(buf, m->pfix + ofs, k);
    return k == n || make_read_file(m, r, ofs + k, (uint8_t *)buf + k, n - k);
}

static int make_write(void *ctx, uint32_t ofs, const void *buf, uint32_t n)
{
    make_t *m = (make_t *)ctx;
    if (m->mem)
    {
        memcpy(m->mem + ofs, buf, n); /* ngo_make() stays inside h->total */
        return 1;
    }
    return ngt_seek(m->out, ofs) == 0 && fwrite(buf, 1, n, m->out) == n && (ofs != 0 || fflush(m->out) == 0);
}

static void make_progress(void *ctx, uint32_t done, uint32_t total)
{
    make_t *m = (make_t *)ctx;
    if (m->progress && m->progress(m->ctx, done, total))
        m->stopped = 1;
}

const char NGT_STOPPED[] = "stopped";

/* g's copy made into the file out, or (out NULL) into mem */
static const char *make_copy(const ngt_game_t *g, const char *out, uint8_t *mem,
                             int (*progress)(void *ctx, uint32_t done, uint32_t total), void *ctx, ngo_header_t *h,
                             char *why, size_t whylen)
{
    make_t m;
    memset(&m, 0, sizeof(m));
    m.g = g;
    m.src_key = -1;
    m.progress = progress;
    m.ctx = ctx;
    m.mem = mem;
    fs_ctx_t *fctx = NULL;
    const char *failed = NULL;
    why[0] = 0;
    if (g->form == NGT_MAMEDIR || g->form == NGT_ZIP)
    {
        if (!(m.mame = mame_open(g, 0, why, whylen, &fctx)))
            return why[0] ? why : "Its files could not be read.";
    }
    else if (g->form == NGT_DARKSOFT && !list_folder(g->path, g->name, &m.ff))
        return "Its files could not be read.";
    uint8_t *buf = (uint8_t *)malloc(MAKE_BUFFER);
    if (!buf)
        failed = "out of memory";
    else if (out && !(m.out = ngt_fopen(out, "wb")))
        failed = "Its copy could not be made.";
    else
    {
        if (m.out)
            ngt_reserve(m.out, h->total);
        const ngo_io_t io = {&m, make_read, make_write, make_progress, buf, MAKE_BUFFER};
        const char *made = ngo_make(&io, h);
        if (made)
        {
            failed = !strcmp(made, "read") ? "Its files could not be read." : "Its copy could not be written.";
            if (m.stopped)
                failed = NGT_STOPPED;
            else if (m.mame && ngm_error(m.mame)[0])
            {
                snprintf(why, whylen, "%s", ngm_error(m.mame));
                failed = why;
            }
        }
        if (m.out && fclose(m.out) != 0 && !failed)
            failed = "Its copy could not be written.";
        if (m.out && failed)
            ngt_remove(out); /* no header, so no copy: not left behind */
    }
    if (m.src)
        fclose(m.src);
    free(m.pfix);
    free(buf);
    mame_close(m.mame, fctx);
    return failed;
}

const char *ngt_make(const ngt_game_t *g, const char *out, int (*progress)(void *ctx, uint32_t done, uint32_t total),
                     void *ctx, ngo_header_t *h, char *why, size_t whylen)
{
    ngo_layout(h, g->set, g->size, g->stamp);
    if (g->copy_only)
        return "it is a copy already";
    char dir[NGT_PATH];
    dir_name(out, dir, sizeof(dir));
    ngt_stat_t ost;
    const uint64_t old = ngt_stat(out, &ost) == 0 && !ost.dir ? ost.size : 0;
    const uint64_t room = ngt_free_space(dir);
    if (room != UINT64_MAX && room + old < (uint64_t)h->total + 64 * 1024)
    {
        snprintf(why, whylen, "no room for its copy (%u MB, %u MB free)", (unsigned)(h->total >> 20),
                 (unsigned)((room + old) >> 20));
        return why;
    }
    return make_copy(g, out, NULL, progress, ctx, h, why, whylen);
}

uint8_t *ngt_make_memory(const ngt_game_t *g, int (*progress)(void *ctx, uint32_t done, uint32_t total), void *ctx,
                         ngo_header_t *h, char *why, size_t whylen)
{
    why[0] = 0;
    if (g->copy_only)
    {
        /* the copy itself, whole */
        char path[NGT_PATH], copy[96];
        snprintf(copy, sizeof(copy), "%s.NGO", g->name);
        uint8_t *mem = NULL;
        FILE *f = NULL;
        if (find_in(g->path, copy, path, sizeof(path)) && ngt_read_header(path, h) && (mem = (uint8_t *)malloc(h->total)) &&
            (f = ngt_fopen(path, "rb")) && fread(mem, 1, h->total, f) == h->total &&
            (uint32_t)mz_crc32(MZ_CRC32_INIT, mem + NGO_HEADER, h->total - NGO_HEADER) == h->data_crc)
        {
            fclose(f);
            return mem;
        }
        if (f)
            fclose(f);
        free(mem);
        snprintf(why, whylen, "%s", "Its optimized copy is damaged.");
        return NULL;
    }
    ngo_layout(h, g->set, g->size, g->stamp);
    uint8_t *mem = (uint8_t *)malloc(h->total);
    if (!mem)
    {
        snprintf(why, whylen, "out of memory (%u MB)", (unsigned)(h->total >> 20));
        return NULL;
    }
    const char *failed = make_copy(g, NULL, mem, progress, ctx, h, why, whylen);
    if (!failed)
        return mem;
    if (failed != why)
        snprintf(why, whylen, "%s", failed);
    free(mem);
    return NULL;
}

int ngt_read_header(const char *path, ngo_header_t *h)
{
    ngt_stat_t st;
    FILE *f = ngt_fopen(path, "rb");
    const int ok = f && ngt_stat(path, &st) == 0 && fread(h, 1, sizeof(*h), f) == sizeof(*h) && ngo_check(h) &&
                   st.size >= h->total;
    if (f)
        fclose(f);
    return ok;
}

int ngt_current(const ngt_game_t *g, const char *out)
{
    ngo_header_t h;
    return ngt_read_header(out, &h) && !strcasecmp(h.set, g->set) && ngo_same_source(&h, g->size, g->stamp);
}

/* --- A folder of ROMs ----------------------------------------------------------------- */

static void logf_(void (*log)(void *, const char *), void *ctx, const char *fmt, const char *a, const char *b)
{
    if (!log)
        return;
    char line[NGT_PATH + 256];
    snprintf(line, sizeof(line), fmt, a, b);
    log(ctx, line);
}

int ngt_scan(const char *root, ngt_list_t *list, int all, void (*log)(void *ctx, const char *line), void *ctx)
{
    char **names = ngt_list(root);
    if (!names)
        return 0;
    enum { MAX_ENTRY = 64 };
    ngt_game_t *found = (ngt_game_t *)malloc(sizeof(ngt_game_t) * MAX_ENTRY);
    for (char **p = names; found && *p; p++)
    {
        char path[NGT_PATH], err[256];
        ngt_join(path, sizeof(path), root, *p);
        const int n = ngt_probe(path, NULL, found, MAX_ENTRY, err, sizeof(err));
        if (!n && err[0])
            logf_(log, ctx, "%s: %s", *p, err);
        for (int i = 0; i < n; i++)
        {
            int j = 0;
            while (!all && j < list->n && strcasecmp(list->g[j].set, found[i].set))
                j++;
            if (all)
                j = list->n;
            if (j < list->n)
            {
                logf_(log, ctx, "%s: the set %s is there already", *p, found[i].set);
                if (found[i].form < list->g[j].form)
                    list->g[j] = found[i];
                continue;
            }
            if (list->n == list->cap)
            {
                const int cap = list->cap ? list->cap * 2 : 256;
                ngt_game_t *more = (ngt_game_t *)realloc(list->g, sizeof(ngt_game_t) * cap);
                if (!more)
                    break;
                list->g = more;
                list->cap = cap;
            }
            list->g[list->n++] = found[i];
        }
    }
    free(found);
    ngt_free_list(names);
    return 1;
}

void ngt_list_free(ngt_list_t *list)
{
    free(list->g);
    memset(list, 0, sizeof(*list));
}
