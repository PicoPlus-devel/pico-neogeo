/*
 * ngoTool's Neo Geo CD discs: see ngt_discs.h.
 */
#include "ngt_discs.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "miniz.h"
#include "ngt_plat.h"

const char *const ngt_disc_form_name[NGT_DISC_FORMS] = {"folder", "cue sheet", "zip"};

#define CHUNK (1u << 20) /* a folder's file is copied in pieces of this size */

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

static int ends_ci(const char *s, const char *ext)
{
    const size_t n = strlen(s), e = strlen(ext);
    return n > e && !strcasecmp(s + n - e, ext);
}

/* the part of a path after its last separator ('/' or '\', in a zip too) */
static const char *base_name(const char *path)
{
    const char *b = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\')
            b = p + 1;
    return b;
}

/* ------------------------------------------------------------------------- */
/* A sheet: the files it names, and why the board could not play it          */
/* ------------------------------------------------------------------------- */

typedef struct
{
    char **file; /* the names its FILE lines give, each once, in their order */
    int n;
    char problem[256];
} cue_t;

static void cue_free(cue_t *c)
{
    for (int i = 0; i < c->n; i++)
        free(c->file[i]);
    free(c->file);
    c->file = NULL;
    c->n = 0;
}

static const char *skip_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    return p;
}

/* the word at p (up to a blank or the line's end) into out */
static const char *word(const char *p, const char *end, char *out, size_t n)
{
    size_t k = 0;
    while (p < end && *p != ' ' && *p != '\t' && *p != '\r')
    {
        if (k + 1 < n)
            out[k++] = *p;
        p++;
    }
    out[k] = 0;
    return p;
}

static void problem(cue_t *c, const char *fmt, ...)
{
    if (c->problem[0])
        return; /* the first one found is the one told */
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(c->problem, sizeof(c->problem), fmt, ap);
    va_end(ap);
}

/* the keyword kw at p, followed by a blank */
static int keyword(const char *p, const char *end, const char *kw)
{
    const size_t n = strlen(kw);
    return (size_t)(end - p) > n && !strncasecmp(p, kw, n) && (p[n] == ' ' || p[n] == '\t');
}

/* The sheet's lines as ngcd_disc.c reads them (parse_cue(), add_file()) */
static void cue_parse(const char *text, size_t len, cue_t *c)
{
    memset(c, 0, sizeof(*c));
    if (len > NGT_CUE_MAX)
    {
        problem(c, "its .cue sheet is larger than %d KB", NGT_CUE_MAX >> 10);
        return;
    }
    const char *end_all = text + len;
    int tracks = 0;
    for (const char *line = text; line < end_all;)
    {
        const char *end = (const char *)memchr(line, '\n', (size_t)(end_all - line));
        const char *next = end ? end + 1 : end_all;
        if (!end)
            end = end_all;
        const char *p = skip_ws(line, end);
        if (keyword(p, end, "FILE"))
        {
            p = skip_ws(p + 4, end);
            char name[512], type[32];
            size_t k = 0;
            int ok = 1;
            if (p < end && *p == '"')
            {
                const char *q = (const char *)memchr(p + 1, '"', (size_t)(end - p - 1));
                if (!q)
                    ok = 0;
                else
                {
                    k = (size_t)(q - p - 1) < sizeof(name) - 1 ? (size_t)(q - p - 1) : sizeof(name) - 1;
                    memcpy(name, p + 1, k);
                    p = q + 1;
                }
            }
            else
            {
                p = word(p, end, name, sizeof(name));
                k = strlen(name);
            }
            name[k] = 0;
            word(skip_ws(p, end), end, type, sizeof(type));
            if (!ok || !k)
                problem(c, "%s", "its .cue sheet has a FILE line the board cannot read");
            else if (strchr(name, '/') || strchr(name, '\\'))
                problem(c, "its .cue sheet names a file in another folder (%s)", name);
            else if (strcasecmp(type, "BINARY") && strcasecmp(type, "WAVE"))
                problem(c, "its tracks are %s files: the board plays BINARY and WAVE tracks", type[0] ? type : "unknown");
            if (!ok || !k)
            {
                line = next;
                continue;
            }
            int seen = 0;
            for (int i = 0; i < c->n && !seen; i++)
                seen = !strcasecmp(c->file[i], name);
            if (!seen)
            {
                char **more = (char **)realloc(c->file, sizeof(char *) * (size_t)(c->n + 1));
                char *copy = (char *)malloc(k + 1);
                if (!more || !copy)
                {
                    free(copy);
                    if (more)
                        c->file = more;
                    problem(c, "%s", "out of memory");
                    return;
                }
                memcpy(copy, name, k + 1);
                c->file = more;
                c->file[c->n++] = copy;
            }
        }
        else if (keyword(p, end, "TRACK"))
        {
            p = skip_ws(p + 5, end);
            char no[16], type[32];
            p = word(p, end, no, sizeof(no));
            word(skip_ws(p, end), end, type, sizeof(type));
            if (!c->n)
                problem(c, "%s", "its .cue sheet has a TRACK before its first FILE");
            else if (strcasecmp(type, "AUDIO") && strcasecmp(type, "MODE1/2048") && strcasecmp(type, "MODE1/2352") &&
                     strcasecmp(type, "MODE2/2352"))
                problem(c, "it has a track of type %s, which the board does not read", type[0] ? type : "unknown");
            tracks++;
        }
        line = next;
    }
    if (!tracks)
        problem(c, "%s", "its .cue sheet names no tracks");
    else if (tracks > NGT_DISC_TRACKS)
        problem(c, "it has more than %d tracks", NGT_DISC_TRACKS);
}

/* ------------------------------------------------------------------------- */
/* The list                                                                  */
/* ------------------------------------------------------------------------- */

static void disc_free(ngt_disc_t *d)
{
    for (int i = 0; i < d->nfiles; i++)
        free(d->file[i]);
    free(d->file);
    free(d->size);
    memset(d, 0, sizeof(*d));
}

void ngt_disc_list_free(ngt_disc_list_t *list)
{
    for (int i = 0; i < list->n; i++)
        disc_free(&list->d[i]);
    free(list->d);
    memset(list, 0, sizeof(*list));
}

/* d into the list (which takes its files); of a name there already the lower
 * form stays */
static void add_disc(ngt_disc_list_t *list, ngt_disc_t *d)
{
    for (int i = 0; i < list->n; i++)
        if (!strcasecmp(list->d[i].name, d->name))
        {
            if (d->form < list->d[i].form)
            {
                disc_free(&list->d[i]);
                list->d[i] = *d;
            }
            else
                disc_free(d);
            return;
        }
    if (list->n == list->cap)
    {
        const int cap = list->cap ? list->cap * 2 : 32;
        ngt_disc_t *more = (ngt_disc_t *)realloc(list->d, sizeof(ngt_disc_t) * (size_t)cap);
        if (!more)
        {
            disc_free(d);
            return;
        }
        list->d = more;
        list->cap = cap;
    }
    list->d[list->n++] = *d;
}

/* d's files: the sheet (with its name in where), then those it names */
static int disc_files(ngt_disc_t *d, const char *sheet, uint64_t sheet_size, const cue_t *c)
{
    d->nfiles = 1 + c->n;
    d->file = (char **)calloc((size_t)d->nfiles, sizeof(char *));
    d->size = (uint64_t *)calloc((size_t)d->nfiles, sizeof(uint64_t));
    if (!d->file || !d->size || !(d->file[0] = strdup(sheet)))
        return 0;
    d->size[0] = sheet_size;
    d->total = sheet_size;
    snprintf(d->problem, sizeof(d->problem), "%s", c->problem);
    return 1;
}

static void sheet_name(ngt_disc_t *d, const char *sheet)
{
    const char *b = base_name(sheet);
    snprintf(d->name, sizeof(d->name), "%.*s", (int)(strlen(b) - 4), b);
}

/* the sheet named sheet in folder dir (names its entries) */
static void folder_disc(ngt_disc_list_t *list, const char *dir, char **names, const char *sheet, int form,
                        const char *from)
{
    char path[NGT_PATH];
    ngt_join(path, sizeof(path), dir, sheet);
    ngt_stat_t st;
    if (ngt_stat(path, &st) != 0 || st.dir)
        return;
    ngt_disc_t d;
    memset(&d, 0, sizeof(d));
    sheet_name(&d, sheet);
    snprintf(d.from, sizeof(d.from), "%s", from);
    snprintf(d.where, sizeof(d.where), "%s", dir);
    d.form = form;
    cue_t c;
    memset(&c, 0, sizeof(c));
    if (st.size > NGT_CUE_MAX)
        problem(&c, "its .cue sheet is larger than %d KB", NGT_CUE_MAX >> 10);
    else
    {
        char *text = (char *)malloc((size_t)st.size + 1);
        FILE *f = text ? ngt_fopen(path, "rb") : NULL;
        const size_t got = f ? fread(text, 1, (size_t)st.size, f) : 0;
        if (f)
            fclose(f);
        if (got == st.size && text)
            cue_parse(text, (size_t)st.size, &c);
        else
            problem(&c, "%s", "its .cue sheet cannot be read");
        free(text);
    }
    if (!disc_files(&d, sheet, st.size, &c))
    {
        cue_free(&c);
        disc_free(&d);
        return;
    }
    for (int i = 0; i < c.n; i++)
    {
        /* its own name in the folder, which may differ in case from the sheet's */
        const char *have = NULL;
        for (int k = 0; names && names[k] && !have; k++)
            if (!strcasecmp(names[k], c.file[i]))
                have = names[k];
        char fp[NGT_PATH];
        ngt_stat_t fs;
        if (have)
            ngt_join(fp, sizeof(fp), dir, have);
        if (!have || ngt_stat(fp, &fs) != 0 || fs.dir)
        {
            if (!d.problem[0])
                snprintf(d.problem, sizeof(d.problem), "%s, which its .cue sheet names, is missing", c.file[i]);
            d.file[1 + i] = strdup(c.file[i]);
            continue;
        }
        d.file[1 + i] = strdup(have);
        d.size[1 + i] = fs.size;
        d.total += fs.size;
    }
    cue_free(&c);
    for (int i = 0; i < d.nfiles; i++)
        if (!d.file[i])
        {
            disc_free(&d);
            return;
        }
    add_disc(list, &d);
}

/* ------------------------------------------------------------------------- */
/* Zips                                                                      */
/* ------------------------------------------------------------------------- */

static size_t zip_read(void *opaque, mz_uint64 ofs, void *buf, size_t n)
{
    FILE *f = (FILE *)opaque;
    if (ngt_seek(f, ofs) != 0)
        return 0;
    return fread(buf, 1, n, f);
}

static int zip_open(mz_zip_archive *z, FILE **f, const char *path)
{
    ngt_stat_t st;
    memset(z, 0, sizeof(*z));
    *f = NULL;
    if (ngt_stat(path, &st) != 0 || st.dir || !(*f = ngt_fopen(path, "rb")))
        return 0;
    z->m_pRead = zip_read;
    z->m_pIO_opaque = *f;
    if (!mz_zip_reader_init(z, st.size, 0))
    {
        fclose(*f);
        *f = NULL;
        return 0;
    }
    return 1;
}

static void zip_close(mz_zip_archive *z, FILE *f)
{
    mz_zip_reader_end(z);
    if (f)
        fclose(f);
}

/* the sheets in the zip at path; 0: it cannot be read */
static int zip_discs(ngt_disc_list_t *list, const char *path, ngt_log_fn log, void *ctx)
{
    mz_zip_archive z;
    FILE *f;
    const char *zname = base_name(path);
    if (!zip_open(&z, &f, path))
    {
        say(log, ctx, "%s: the zip cannot be read", zname);
        return 0;
    }
    const mz_uint n = mz_zip_reader_get_num_files(&z);
    int found = 0;
    for (mz_uint i = 0; i < n; i++)
    {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory || !ends_ci(st.m_filename, ".cue") ||
            base_name(st.m_filename)[0] == '.')
            continue;
        found++;
        ngt_disc_t d;
        memset(&d, 0, sizeof(d));
        sheet_name(&d, st.m_filename);
        snprintf(d.from, sizeof(d.from), "%s", zname);
        snprintf(d.where, sizeof(d.where), "%s", path);
        d.form = NGT_DISC_ZIP;
        cue_t c;
        memset(&c, 0, sizeof(c));
        char *text = NULL;
        size_t got = 0;
        if (st.m_uncomp_size > NGT_CUE_MAX)
            problem(&c, "its .cue sheet is larger than %d KB", NGT_CUE_MAX >> 10);
        else if ((text = (char *)mz_zip_reader_extract_to_heap(&z, i, &got, 0)) != NULL)
            cue_parse(text, got, &c);
        else
            problem(&c, "%s", "its .cue sheet cannot be unpacked (the zip is broken)");
        mz_free(text);
        if (!disc_files(&d, st.m_filename, st.m_uncomp_size, &c))
        {
            cue_free(&c);
            disc_free(&d);
            continue;
        }
        /* the files it names, beside it in the zip */
        const size_t dir_len = (size_t)(base_name(st.m_filename) - st.m_filename);
        for (int t = 0; t < c.n; t++)
        {
            mz_zip_archive_file_stat ts;
            int have = 0;
            for (mz_uint k = 0; k < n && !have; k++)
                if (mz_zip_reader_file_stat(&z, k, &ts) && !ts.m_is_directory &&
                    strlen(ts.m_filename) == dir_len + strlen(c.file[t]) &&
                    !strncmp(ts.m_filename, st.m_filename, dir_len) && !strcasecmp(ts.m_filename + dir_len, c.file[t]))
                    have = 1;
            if (!have)
            {
                if (!d.problem[0])
                    snprintf(d.problem, sizeof(d.problem), "%s, which its .cue sheet names, is missing", c.file[t]);
                d.file[1 + t] = strdup(c.file[t]);
                continue;
            }
            d.file[1 + t] = strdup(ts.m_filename);
            d.size[1 + t] = ts.m_uncomp_size;
            d.total += ts.m_uncomp_size;
        }
        cue_free(&c);
        int whole = 1;
        for (int k = 0; k < d.nfiles; k++)
            whole &= d.file[k] != NULL;
        if (whole)
            add_disc(list, &d);
        else
            disc_free(&d);
    }
    zip_close(&z, f);
    if (!found)
        say(log, ctx, "%s: no .cue sheet in the zip", zname);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Finding the discs                                                         */
/* ------------------------------------------------------------------------- */

static const char CHD_NOTE[] = "a CHD image, which picoNeoGeo does not read: chdman extractcd makes its .cue sheet and tracks";

/* a folder that may be a disc's: its sheets */
static void sub_folder(ngt_disc_list_t *list, const char *dir, const char *name, ngt_log_fn log, void *ctx)
{
    char **names = ngt_list(dir);
    if (!names)
        return;
    int sheets = 0, chd = 0, tracks = 0;
    for (int i = 0; names[i]; i++)
    {
        if (names[i][0] == '.')
            continue;
        if (ends_ci(names[i], ".cue"))
        {
            folder_disc(list, dir, names, names[i], NGT_DISC_FOLDER, name);
            sheets++;
        }
        chd += ends_ci(names[i], ".chd");
        tracks += ends_ci(names[i], ".bin") || ends_ci(names[i], ".iso") || ends_ci(names[i], ".img");
    }
    if (!sheets && chd)
        say(log, ctx, "%s: %s", name, CHD_NOTE);
    else if (!sheets && tracks)
        say(log, ctx, "%s: no .cue sheet in it", name);
    ngt_free_list(names);
}

static int by_name(const void *a, const void *b)
{
    const ngt_disc_t *x = (const ngt_disc_t *)a, *y = (const ngt_disc_t *)b;
    const int t = strcasecmp(x->name, y->name);
    return t ? t : strcmp(x->name, y->name);
}

int ngt_disc_scan(const char *src, ngt_disc_list_t *list, ngt_log_fn log, void *ctx)
{
    ngt_stat_t st;
    if (ngt_stat(src, &st) != 0)
        return 0;
    if (!st.dir)
    {
        const char *name = base_name(src);
        if (ends_ci(name, ".cue"))
        {
            char dir[NGT_PATH];
            const size_t dl = (size_t)(name - src);
            snprintf(dir, sizeof(dir), "%.*s", (int)(dl > 1 ? dl - 1 : dl), src);
            if (!dir[0])
                snprintf(dir, sizeof(dir), "%s", ".");
            char **names = ngt_list(dir);
            folder_disc(list, dir, names, name, NGT_DISC_CUE, name);
            if (names)
                ngt_free_list(names);
        }
        else if (ends_ci(name, ".zip"))
            zip_discs(list, src, log, ctx);
        else if (ends_ci(name, ".chd"))
            say(log, ctx, "%s: %s", name, CHD_NOTE);
        else
            say(log, ctx, "%s: not a disc (a .cue sheet, a zip, or a folder of discs)", name);
    }
    else
    {
        char **names = ngt_list(src);
        if (!names)
            return 0;
        for (int i = 0; names[i]; i++)
        {
            const char *name = names[i];
            if (name[0] == '.')
                continue;
            char path[NGT_PATH];
            ngt_join(path, sizeof(path), src, name);
            ngt_stat_t es;
            if (ngt_stat(path, &es) != 0)
                continue;
            if (es.dir)
                sub_folder(list, path, name, log, ctx);
            else if (ends_ci(name, ".cue"))
                folder_disc(list, src, names, name, NGT_DISC_CUE, name);
            else if (ends_ci(name, ".zip"))
                zip_discs(list, path, log, ctx);
            else if (ends_ci(name, ".chd"))
                say(log, ctx, "%s: %s", name, CHD_NOTE);
        }
        ngt_free_list(names);
    }
    if (list->n > 1)
        qsort(list->d, (size_t)list->n, sizeof(ngt_disc_t), by_name);
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Their copies                                                              */
/* ------------------------------------------------------------------------- */

void ngt_disc_dest(char *out, size_t n, const char *card, const char *folder)
{
    if (card)
    {
        char roms[NGT_PATH];
        ngt_join(roms, sizeof(roms), card, "roms");
        ngt_join(out, n, roms, "neogeocd");
    }
    else
        snprintf(out, n, "%s", folder);
}

int ngt_disc_state(const char *dest, const ngt_disc_t *d)
{
    if (d->problem[0])
        return NGT_LEFT_OUT;
    char dir[NGT_PATH];
    ngt_join(dir, sizeof(dir), dest, d->name);
    ngt_stat_t st;
    if (ngt_stat(dir, &st) != 0 || !st.dir)
        return NGT_MISSING;
    for (int i = 0; i < d->nfiles; i++)
    {
        char path[NGT_PATH];
        ngt_join(path, sizeof(path), dir, base_name(d->file[i]));
        if (ngt_stat(path, &st) != 0 || st.dir || st.size != d->size[i])
            return NGT_OLD;
    }
    return NGT_CURRENT;
}

int64_t ngt_disc_room(const char *dest, const ngt_disc_t *d, const ngt_disk_t *k)
{
    char dir[NGT_PATH], path[NGT_PATH];
    ngt_stat_t st;
    ngt_join(dir, sizeof(dir), dest, d->name);
    int64_t room = ngt_stat(dir, &st) == 0 ? 0 : k->cluster;
    for (int i = 0; i < d->nfiles; i++)
    {
        room += ngt_on_disk(k, d->size[i]);
        ngt_join(path, sizeof(path), dir, base_name(d->file[i]));
        if (ngt_stat(path, &st) == 0 && !st.dir)
            room -= ngt_on_disk(k, st.size);
    }
    return room;
}

typedef struct
{
    FILE *out;
    int (*progress)(void *ctx, uint64_t done, uint64_t total);
    void *pctx;
    uint64_t before, total, written;
    int stopped, write_failed;
} sink_t;

static int sink(sink_t *s, const void *buf, size_t n)
{
    if (fwrite(buf, 1, n, s->out) != n)
    {
        s->write_failed = 1;
        return 0;
    }
    s->written += n;
    if (s->progress && s->progress(s->pctx, s->before + s->written, s->total))
    {
        s->stopped = 1;
        return 0;
    }
    return 1;
}

static size_t zip_sink(void *opaque, mz_uint64 ofs, const void *buf, size_t n)
{
    (void)ofs;
    return sink((sink_t *)opaque, buf, n) ? n : 0;
}

/* one of d's files to out: 1 copied, 0 failed (why), -1 stopped */
static int copy_file(const ngt_disc_t *d, int i, mz_zip_archive *z, const char *out, sink_t *s, char *why, size_t n)
{
    const char *name = base_name(d->file[i]);
    s->out = ngt_fopen(out, "wb");
    if (!s->out)
    {
        snprintf(why, n, "%s cannot be written", name);
        return 0;
    }
    ngt_reserve(s->out, d->size[i]);
    s->written = 0;
    s->stopped = s->write_failed = 0;
    int ok = 1;
    if (d->form == NGT_DISC_ZIP)
    {
        int index = mz_zip_reader_locate_file(z, d->file[i], NULL, MZ_ZIP_FLAG_CASE_SENSITIVE);
        ok = index >= 0 && mz_zip_reader_extract_to_callback(z, (mz_uint)index, zip_sink, s, 0);
        if (!ok && !s->stopped && !s->write_failed)
            snprintf(why, n, "%s cannot be unpacked (the zip is broken)", name);
    }
    else
    {
        char from[NGT_PATH];
        ngt_join(from, sizeof(from), d->where, d->file[i]);
        FILE *f = ngt_fopen(from, "rb");
        uint8_t *buf = f ? (uint8_t *)malloc(CHUNK) : NULL;
        ok = buf != NULL;
        while (ok)
        {
            const size_t got = fread(buf, 1, CHUNK, f);
            if (!got)
                break;
            ok = sink(s, buf, got);
        }
        if (ok && (!f || ferror(f)))
            ok = 0;
        if (!ok && !s->stopped && !s->write_failed)
            snprintf(why, n, "%s cannot be read", name);
        free(buf);
        if (f)
            fclose(f);
    }
    if (fclose(s->out) != 0 && ok)
    {
        ok = 0;
        s->write_failed = 1;
    }
    s->out = NULL;
    ngt_stat_t st;
    if (ok && (ngt_stat(out, &st) != 0 || st.size != d->size[i]))
    {
        ok = 0;
        s->write_failed = 1;
    }
    if (s->write_failed)
        snprintf(why, n, "%s cannot be written", name);
    if (!ok)
        ngt_remove(out);
    s->before += d->size[i];
    return ok ? 1 : s->stopped ? -1 : 0;
}

int ngt_disc_copy(const char *dest, const ngt_disc_t *d, int (*progress)(void *ctx, uint64_t done, uint64_t total),
                  void *pctx, ngt_log_fn log, void *ctx)
{
    if (d->problem[0])
    {
        say(log, ctx, "%s: left out: %s", d->name, d->problem);
        return 0;
    }
    char dir[NGT_PATH], out[NGT_PATH], why[NGT_PATH + 64] = "";
    ngt_join(dir, sizeof(dir), dest, d->name);
    if (ngt_mkdirs(dir) != 0)
    {
        say(log, ctx, "%s: failed: %s cannot be made", d->name, dir);
        return 0;
    }
    /* room for it, with the space of what it replaces */
    ngt_disk_t k;
    ngt_disk(dir, &k);
    const int64_t need = ngt_disc_room(dest, d, &k);
    if (k.free != UINT64_MAX && need > 0 && k.free < (uint64_t)need)
    {
        say(log, ctx, "%s: failed: it needs %.1f MB, the disk has %.1f MB free", d->name, need / 1048576.0,
            k.free / 1048576.0);
        ngt_rmdir(dir); /* when nothing is in it */
        return 0;
    }
    /* the sheet away first: the board lists the folder only once it is back */
    ngt_join(out, sizeof(out), dir, base_name(d->file[0]));
    ngt_remove(out);
    mz_zip_archive z;
    FILE *zf = NULL;
    if (d->form == NGT_DISC_ZIP && !zip_open(&z, &zf, d->where))
    {
        say(log, ctx, "%s: failed: %s cannot be read", d->name, d->from);
        return 0;
    }
    sink_t s;
    memset(&s, 0, sizeof(s));
    s.progress = progress;
    s.pctx = pctx;
    s.total = d->total;
    const double t0 = ngt_now();
    int r = 1;
    for (int k = 1; k <= d->nfiles && r == 1; k++)
    {
        const int i = k % d->nfiles; /* the tracks, then the sheet */
        ngt_join(out, sizeof(out), dir, base_name(d->file[i]));
        r = copy_file(d, i, d->form == NGT_DISC_ZIP ? &z : NULL, out, &s, why, sizeof(why));
    }
    if (d->form == NGT_DISC_ZIP)
        zip_close(&z, zf);
    if (r != 1)
        ngt_rmdir(dir); /* when nothing is left in it */
    if (r < 0)
        say(log, ctx, "%s: stopped: its copy is not whole, and the board leaves it out", d->name);
    else if (r == 0)
        say(log, ctx, "%s: failed: %s", d->name, why);
    else
        say(log, ctx, "%s: copied from %s, %d files, %.1f MB, %.1f s", d->name, d->from, d->nfiles,
            d->total / 1048576.0, ngt_now() - t0);
    return r;
}

int ngt_disc_dup(ngt_disc_t *out, const ngt_disc_t *d)
{
    *out = *d;
    out->file = (char **)calloc((size_t)d->nfiles + 1, sizeof(char *));
    out->size = (uint64_t *)malloc(sizeof(uint64_t) * ((size_t)d->nfiles + 1));
    out->nfiles = 0;
    int ok = out->file && out->size;
    for (int i = 0; ok && i < d->nfiles; i++)
    {
        const size_t l = strlen(d->file[i]) + 1;
        ok = (out->file[i] = (char *)malloc(l)) != NULL;
        if (ok)
        {
            memcpy(out->file[i], d->file[i], l);
            out->size[i] = d->size[i];
            out->nfiles++;
        }
    }
    if (!ok)
        disc_free(out);
    return ok;
}

void ngt_disc_free(ngt_disc_t *d)
{
    disc_free(d);
}

typedef struct
{
    char *s;
    size_t n;
} last_line_t;

static void last_line(void *ctx, const char *line)
{
    const last_line_t *l = (const last_line_t *)ctx;
    snprintf(l->s, l->n, "%s", line);
}

int ngt_disc_open(const char *dest, const ngt_disc_t *d, char *cue, size_t cuelen, char *temp, size_t templen,
                  int (*progress)(void *ctx, uint64_t done, uint64_t total), void *pctx, char *err, size_t errlen)
{
    char dir[NGT_PATH];
    temp[0] = 0;
    if (d->problem[0] || !d->nfiles)
    {
        snprintf(err, errlen, "%s: %s", d->name, d->problem);
        return 0;
    }
    if (d->form != NGT_DISC_ZIP)
    {
        ngt_join(cue, cuelen, d->where, d->file[0]);
        return 1;
    }
    if (dest && ngt_disc_state(dest, d) == NGT_CURRENT)
        ngt_join(dir, sizeof(dir), dest, d->name);
    else
    {
        if (ngt_temp_dir(temp, templen) != 0)
        {
            temp[0] = 0;
            snprintf(err, errlen, "%s", "no folder for temporary files can be made");
            return 0;
        }
        last_line_t l = {err, errlen};
        const int r = ngt_disc_copy(temp, d, progress, pctx, last_line, &l);
        if (r != 1)
        {
            ngt_disc_close(d, temp);
            temp[0] = 0;
            return r;
        }
        ngt_join(dir, sizeof(dir), temp, d->name);
    }
    ngt_join(cue, cuelen, dir, base_name(d->file[0]));
    return 1;
}

void ngt_disc_close(const ngt_disc_t *d, const char *temp)
{
    if (!temp[0])
        return;
    char dir[NGT_PATH], path[NGT_PATH];
    ngt_join(dir, sizeof(dir), temp, d->name);
    for (int i = 0; i < d->nfiles; i++)
    {
        ngt_join(path, sizeof(path), dir, base_name(d->file[i]));
        ngt_remove(path);
    }
    ngt_rmdir(dir);
    ngt_rmdir(temp);
}

void ngt_disc_count(const char *dest, char *note, size_t n)
{
    note[0] = 0;
    char **names = ngt_list(dest);
    if (!names)
        return;
    int discs = 0;
    for (int i = 0; names[i]; i++)
    {
        if (names[i][0] == '.')
            continue;
        char path[NGT_PATH];
        ngt_join(path, sizeof(path), dest, names[i]);
        ngt_stat_t st;
        if (ngt_stat(path, &st) != 0)
            continue;
        if (!st.dir)
        {
            discs += ends_ci(names[i], ".cue");
            continue;
        }
        char **sub = ngt_list(path);
        int sheet = 0;
        for (int k = 0; sub && sub[k] && !sheet; k++)
            sheet = sub[k][0] != '.' && ends_ci(sub[k], ".cue");
        if (sub)
            ngt_free_list(sub);
        discs += sheet;
    }
    ngt_free_list(names);
    if (!discs)
        return;
    /* the cartridge games come first, the discs get what is left of the list */
    char roms[NGT_PATH], carts[NGT_PATH];
    ngt_join(roms, sizeof(roms), dest, "..");
    ngt_join(carts, sizeof(carts), roms, "neogeo");
    ngt_list_t list = {0};
    ngt_scan(carts, &list, 0, NULL, NULL);
    const int games = list.n;
    ngt_list_free(&list);
    int room = games < NGT_MAX_GAMES ? NGT_MAX_GAMES - games : 0;
    if (room > NGT_MAX_DISCS)
        room = NGT_MAX_DISCS;
    if (discs > room)
        snprintf(note, n, "the card holds %d games and %d discs: the board lists %d of the discs", games, discs, room);
}

void ngt_disc_banner(const char *dest, char *line, size_t n)
{
    snprintf(line, n, "ngoTool %s: Neo Geo CD discs, copied as they are, into %s", NGT_VERSION, dest);
}
