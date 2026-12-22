/*
 * ngoTool's standard pictures: see ngt_pictures.h.
 */
#include "ngt_pictures.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "miniz.h"
#include "ngt_plat.h"

#define MAX_ZIP (64u << 20)        /* the set is 7 MB */
#define MAX_LIST (4u << 20)        /* the releases' list */
#define MAX_FILE (4u << 20)
#define MAX_FILES 4096
#define REL_MAX 320
#define LIST_TIMEOUT 15
#define ZIP_TIMEOUT 60

static const char *const own_records[] = {"release.txt", "installed.txt", "picked.txt"};

/* The zip's two sets of pictures and their folders on the card (below
 * Metadata, case ignored): the cartridges' by their sets' names, and the Neo
 * Geo CD discs' by the names of their cue sheets, which hold spaces, brackets,
 * commas and the like (loose: the names a card's FAT takes). Each folder keeps
 * its own records. */
typedef struct
{
    const char *zip_dir, *card_dir;
    int loose;
} pic_set_t;

static const pic_set_t pic_sets[] = {{"metadata/neogeo/", "neogeo", 0}, {"metadata/neogeocd/", "neogeocd", 1}};
#define SETS 2
#define DISC_SET 1

enum
{
    ADD,
    UPDATE,
    CURRENT,
    KEEP_PICKED,
    KEEP_MINE
};

typedef struct
{
    unsigned index;      /* in the zip */
    int set;             /* pic_sets[] */
    char rel[REL_MAX];   /* below the set's folder, as the zip names it */
    uint32_t crc, size;
    char path[NGT_PATH]; /* on the card */
    int action;
} entry_t;

typedef struct
{
    char rel[REL_MAX];
    uint32_t crc;
    int seen; /* installed.txt: in the new set; picked.txt: replaced by the standard one */
} record_t;

static void say(ngt_log_fn log, void *ctx, const char *fmt, ...)
{
    char line[2 * NGT_PATH];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (log)
        log(ctx, line);
}

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return -1;
}

/* --- Files ---------------------------------------------------------------------------- */

/* the whole file, malloc'd (one byte more, 0); -1: not there, unreadable or
 * larger than max */
static int read_all(const char *path, uint64_t max, uint8_t **data, size_t *len)
{
    ngt_stat_t st;
    *data = NULL;
    *len = 0;
    if (ngt_stat(path, &st) != 0 || st.dir || st.size > max)
        return -1;
    FILE *f = ngt_fopen(path, "rb");
    uint8_t *b = f ? (uint8_t *)malloc((size_t)st.size + 1) : NULL;
    const int ok = b && fread(b, 1, (size_t)st.size, f) == (size_t)st.size;
    if (f)
        fclose(f);
    if (!ok)
    {
        free(b);
        return -1;
    }
    b[st.size] = 0;
    *data = b;
    *len = (size_t)st.size;
    return 0;
}

static int file_crc(const char *path, uint32_t *crc)
{
    uint8_t *d;
    size_t n;
    if (read_all(path, MAX_FILE, &d, &n) != 0)
        return -1;
    *crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, d, n);
    free(d);
    return 0;
}

int ngt_write_whole(const char *path, const void *data, size_t len)
{
    char tmp[NGT_PATH + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = ngt_fopen(tmp, "wb");
    if (!f)
        return -1;
    int ok = fwrite(data, 1, len, f) == len;
    ok &= fclose(f) == 0;
    if (ok && ngt_rename(tmp, path) == 0)
        return 0;
    ngt_remove(tmp);
    return -1;
}

/* the entry of dir named name, case ignored (FAT ignores it, a PC's disk may
 * not): out is it, else dir/name. 1: there. */
static int find_ci(const char *dir, const char *name, char *out, size_t n)
{
    char **names = ngt_list(dir);
    const char *hit = NULL;
    for (char **p = names; p && *p && !hit; p++)
        if (!strcasecmp(*p, name))
            hit = *p;
    ngt_join(out, n, dir, hit ? hit : name);
    ngt_free_list(names);
    return hit != NULL;
}

/* the card's folder of the set (/metadata/neogeo, /metadata/neogeocd), there
 * or not */
static void set_dir(const char *card, int set, char *out, size_t n)
{
    char meta[NGT_PATH];
    find_ci(card, "Metadata", meta, sizeof(meta));
    find_ci(meta, pic_sets[set].card_dir, out, n);
}

/* the card holds Neo Geo CD discs (/roms/neogeocd) */
static int card_has_discs(const char *card)
{
    char roms[NGT_PATH], cd[NGT_PATH];
    ngt_stat_t st;
    find_ci(card, "roms", roms, sizeof(roms));
    return find_ci(roms, "neogeocd", cd, sizeof(cd)) && ngt_stat(cd, &st) == 0 && st.dir;
}

/* --- Records ---------------------------------------------------------------------------- */

/* the lines of a record file, without '#' lines and blanks, each to fn */
static void read_lines(const char *path, void (*fn)(void *, char *), void *arg)
{
    uint8_t *d;
    size_t n;
    if (read_all(path, MAX_LIST, &d, &n) != 0)
        return;
    for (char *s = (char *)d, *e; s && *s; s = e)
    {
        e = strchr(s, '\n');
        if (e)
            *e++ = 0;
        size_t l = strlen(s);
        while (l && (s[l - 1] == '\r' || s[l - 1] == ' ' || s[l - 1] == '\t'))
            s[--l] = 0;
        while (*s == ' ' || *s == '\t')
            s++;
        if (*s && *s != '#')
            fn(arg, s);
    }
    free(d);
}

typedef struct
{
    record_t *r;
    int n, cap;
} records_t;

static void add_record(records_t *rs, const char *rel, uint32_t crc)
{
    if (rs->n == rs->cap)
    {
        const int cap = rs->cap ? 2 * rs->cap : 256;
        record_t *r = (record_t *)realloc(rs->r, (size_t)cap * sizeof(*r));
        if (!r)
            return;
        rs->r = r;
        rs->cap = cap;
    }
    record_t *r = &rs->r[rs->n++];
    snprintf(r->rel, sizeof(r->rel), "%s", rel);
    r->crc = crc;
    r->seen = 0;
}

static void installed_line(void *arg, char *s)
{
    char *end;
    const unsigned long crc = strtoul(s, &end, 16);
    if (end == s + 8 && *end == ' ' && end[1])
        add_record((records_t *)arg, end + 1, (uint32_t)crc);
}

static void picked_line(void *arg, char *s)
{
    add_record((records_t *)arg, s, 0);
}

static record_t *find_record(const records_t *rs, const char *rel)
{
    for (int i = 0; i < rs->n; i++)
        if (!strcasecmp(rs->r[i].rel, rel))
            return &rs->r[i];
    return NULL;
}

static void read_tag(const char *dir, char *tag, size_t taglen)
{
    char path[NGT_PATH];
    uint8_t *d;
    size_t n;
    tag[0] = 0;
    find_ci(dir, "release.txt", path, sizeof(path));
    if (read_all(path, 256, &d, &n) != 0)
        return;
    char *s = (char *)d;
    s[strcspn(s, "\r\n")] = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    snprintf(tag, taglen, "%.31s", s);
    free(d);
}

void ngt_pictures_card(const char *card, char *tag, size_t taglen, int *files)
{
    char dir[NGT_PATH], path[NGT_PATH];
    *files = 0;
    for (int s = SETS - 1; s >= 0; s--)
    {
        records_t rs = {0};
        set_dir(card, s, dir, sizeof(dir));
        read_tag(dir, tag, taglen); /* the cartridges' set's, read last */
        find_ci(dir, "installed.txt", path, sizeof(path));
        read_lines(path, installed_line, &rs);
        *files += rs.n;
        free(rs.r);
    }
}

/* --- Releases ---------------------------------------------------------------------------- */

/* vN.N or vN.N.N, each number of 1 to 9 digits: its numbers in key[]; 0: not a tag */
static int tag_key(const char *t, unsigned key[3])
{
    int parts = 0;
    key[0] = key[1] = key[2] = 0;
    if (!t || *t++ != 'v')
        return 0;
    for (;;)
    {
        int digits = 0;
        unsigned v = 0;
        while (*t >= '0' && *t <= '9' && digits < 10)
            v = v * 10 + (unsigned)(*t++ - '0'), digits++;
        if (!digits || digits > 9 || parts == 3)
            return 0;
        key[parts++] = v;
        if (!*t)
            return parts >= 2;
        if (*t++ != '.')
            return 0;
    }
}

static int key_cmp(const unsigned a[3], const unsigned b[3])
{
    for (int i = 0; i < 3; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

static int is_web(const char *url)
{
    return !strncmp(url, "https://", 8) || !strncmp(url, "http://", 7);
}

typedef struct
{
    uint8_t *data;
    size_t len, cap, limit;
    int (*progress)(void *, uint64_t, uint64_t);
    void *ctx;
    int too_large, stopped;
} fetch_t;

static int fetch_sink(void *arg, const void *data, size_t len, int64_t total)
{
    fetch_t *f = (fetch_t *)arg;
    if (f->len + len > f->limit)
        return f->too_large = 1;
    if (f->len + len + 1 > f->cap)
    {
        size_t cap = f->cap ? f->cap : 1 << 16;
        while (cap < f->len + len + 1)
            cap *= 2;
        uint8_t *d = (uint8_t *)realloc(f->data, cap);
        if (!d)
            return f->too_large = 1;
        f->data = d;
        f->cap = cap;
    }
    memcpy(f->data + f->len, data, len);
    f->len += len;
    f->data[f->len] = 0;
    if (f->progress && f->progress(f->ctx, f->len, total > 0 ? (uint64_t)total : 0))
        return f->stopped = 1;
    return 0;
}

int ngt_fetch(const char *url, size_t limit, int timeout, int (*progress)(void *, uint64_t, uint64_t), void *ctx,
                 uint8_t **data, size_t *len, int *status, char *err, size_t errlen)
{
    fetch_t f = {0};
    *status = 0;
    *data = NULL;
    *len = 0;
    if (!is_web(url))
    {
        if (read_all(url, limit, data, len) != 0)
            return fail(err, errlen, "%s: cannot be read", url);
        return 0;
    }
    f.limit = limit;
    f.progress = progress;
    f.ctx = ctx;
    char why[256] = "";
    const int r = ngt_http_get(url, fetch_sink, &f, status, timeout, why, sizeof(why));
    if (r != 0 || f.too_large || f.stopped)
    {
        free(f.data);
        if (f.stopped)
            return fail(err, errlen, "%s", "stopped");
        if (f.too_large)
            return fail(err, errlen, "%s", "the answer is too large");
        return fail(err, errlen, "%s", why[0] ? why : "no answer");
    }
    if (!f.data && !(f.data = (uint8_t *)calloc(1, 1)))
        return fail(err, errlen, "%s", "out of memory");
    *data = f.data;
    *len = f.len;
    return 0;
}

static const char *str_field(const cJSON *o, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

int ngt_pictures_latest(ngt_release_t *rel, char *err, size_t errlen)
{
    const char *list_url = getenv("NGT_RELEASES"), *asset_name = getenv("NGT_ASSET");
    if (!list_url || !*list_url)
        list_url = NGT_RELEASES_URL;
    if (!asset_name || !*asset_name)
        asset_name = NGT_PICTURES_ASSET;
    memset(rel, 0, sizeof(*rel));
    uint8_t *text;
    size_t len;
    int status;
    char why[256];
    if (ngt_fetch(list_url, MAX_LIST, LIST_TIMEOUT, NULL, NULL, &text, &len, &status, why, sizeof(why)) != 0)
    {
        if (status == 404)
            return fail(err, errlen, "the releases cannot be read (HTTP 404: the repository is private or gone): "
                                     "install from a zip file instead");
        if (status == 403 || status == 429)
            return fail(err, errlen, "GitHub refuses more questions for now (HTTP %d; it answers 60 an hour): "
                                     "try again later, or install from a zip file", status);
        return fail(err, errlen, "the releases cannot be read: %s", why);
    }
    cJSON *list = cJSON_ParseWithLength((const char *)text, len);
    free(text);
    if (!cJSON_IsArray(list))
    {
        cJSON_Delete(list);
        return fail(err, errlen, "%s", "the answer is not a list of releases");
    }
    unsigned best[3] = {0, 0, 0};
    const cJSON *r;
    cJSON_ArrayForEach(r, list)
    {
        unsigned key[3];
        const char *tag = cJSON_IsObject(r) ? str_field(r, "tag_name") : NULL;
        /* the workflow does not mark a trial such as v0.2-alpha as a
         * prerelease: the tag's form sets it apart */
        if (!tag || !tag_key(tag, key) || cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "draft")) ||
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(r, "prerelease")) || (rel->tag[0] && key_cmp(key, best) <= 0))
            continue;
        const cJSON *assets = cJSON_GetObjectItemCaseSensitive(r, "assets"), *a;
        cJSON_ArrayForEach(a, assets)
        {
            const char *name = cJSON_IsObject(a) ? str_field(a, "name") : NULL, *url = name ? str_field(a, "browser_download_url") : NULL;
            const char *state = name ? str_field(a, "state") : NULL;
            const cJSON *size = name ? cJSON_GetObjectItemCaseSensitive(a, "size") : NULL;
            if (!name || strcmp(name, asset_name) || strlen(name) >= sizeof(rel->asset) || !url || (state && strcmp(state, "uploaded")) || !cJSON_IsNumber(size) ||
                size->valuedouble < 0 || size->valuedouble > MAX_ZIP || strlen(url) >= sizeof(rel->url) ||
                (is_web(list_url) && strncmp(url, "https://", 8)))
                continue;
            memcpy(best, key, sizeof(best));
            snprintf(rel->tag, sizeof(rel->tag), "%s", tag);
            snprintf(rel->asset, sizeof(rel->asset), "%s", name);
            snprintf(rel->url, sizeof(rel->url), "%s", url);
            rel->size = (uint64_t)size->valuedouble;
            break;
        }
    }
    cJSON_Delete(list);
    if (!rel->tag[0])
        return fail(err, errlen, "no release holds %s yet", asset_name);
    return 0;
}

/* --- Installing ------------------------------------------------------------------------- */

static int name_char(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
           c == '.';
}

/* s well formed UTF-8 (no overlong forms, no surrogates) */
static int utf8_ok(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p;)
    {
        if (*p < 0x80)
        {
            p++;
            continue;
        }
        int more;
        unsigned c;
        if ((*p & 0xe0) == 0xc0)
            more = 1, c = *p & 0x1fu;
        else if ((*p & 0xf0) == 0xe0)
            more = 2, c = *p & 0x0fu;
        else if ((*p & 0xf8) == 0xf0)
            more = 3, c = *p & 0x07u;
        else
            return 0;
        p++;
        for (int i = 0; i < more; i++, p++)
        {
            if ((*p & 0xc0) != 0x80)
                return 0;
            c = c << 6 | (*p & 0x3fu);
        }
        if ((more == 1 && c < 0x80) || (more == 2 && (c < 0x800 || (c >= 0xd800 && c <= 0xdfff))) ||
            (more == 3 && (c < 0x10000 || c > 0x10ffff)))
            return 0;
    }
    return 1;
}

/* a character a loose name may hold: none of Windows' forbidden ones */
static int loose_char(unsigned char c)
{
    return c >= 0x20 && c != 0x7f && !strchr("<>:\"\\|?*", c);
}

/* a path below the set's folder that may be written, 6 deep at most, no part
 * a device name of Windows. Strict (the cartridges' set): parts of letters,
 * digits, _ - and . (not first), 64 at most. Loose (the discs'): parts of up
 * to 255 bytes of UTF-8 without Windows' forbidden characters, not starting
 * with a space or a dot, not ending with a space or a dot (Windows drops
 * those), the whole not starting with '#' (a comment in the records). */
static int safe_rel(const char *rel, int loose)
{
    static const char *const devices[] = {"con", "prn", "aux", "nul", "com", "lpt"};
    if (strlen(rel) >= REL_MAX || (loose && (rel[0] == '#' || !utf8_ok(rel))))
        return 0;
    int parts = 0;
    for (const char *p = rel; *p;)
    {
        const char *e = strchr(p, '/');
        const size_t l = e ? (size_t)(e - p) : strlen(p);
        if (!l || l > (loose ? 255u : 64u) || p[0] == '.' || ++parts > 6)
            return 0;
        if (loose && (p[0] == ' ' || p[l - 1] == ' ' || p[l - 1] == '.'))
            return 0;
        for (size_t i = 0; i < l; i++)
            if (loose ? !loose_char((unsigned char)p[i]) : !name_char(p[i]))
                return 0;
        size_t stem = 0;
        while (stem < l && p[stem] != '.')
            stem++;
        while (stem && p[stem - 1] == ' ') /* "CON .555" is CON to Windows */
            stem--;
        for (int d = 0; d < 6; d++)
            if ((stem == 3 && !strncasecmp(p, devices[d], 3)) ||
                (d >= 4 && stem == 4 && !strncasecmp(p, devices[d], 3) && p[3] >= '0' && p[3] <= '9'))
                return 0;
        if (!e)
            return 1;
        p = e + 1;
    }
    return 0; /* ends in '/' */
}

static int by_rel(const void *a, const void *b)
{
    const entry_t *x = (const entry_t *)a, *y = (const entry_t *)b;
    return x->set != y->set ? x->set - y->set : strcmp(x->rel, y->rel);
}

/* each entry's place on the card: its folders and name as the card has them
 * (case ignored), else as the zip has them */
static void place_entries(const char *dir, entry_t *e, int n)
{
    char last[REL_MAX] = "\1", where[NGT_PATH] = "";
    char **names = NULL;
    for (int i = 0; i < n; i++)
    {
        const char *slash = strrchr(e[i].rel, '/');
        const size_t dl = slash ? (size_t)(slash - e[i].rel) : 0;
        if (strlen(last) != dl || strncmp(last, e[i].rel, dl))
        {
            snprintf(last, sizeof(last), "%.*s", (int)dl, e[i].rel);
            snprintf(where, sizeof(where), "%s", dir);
            for (const char *p = last; *p;)
            {
                const char *s = strchr(p, '/');
                char part[REL_MAX], next[NGT_PATH];
                snprintf(part, sizeof(part), "%.*s", s ? (int)(s - p) : (int)strlen(p), p);
                find_ci(where, part, next, sizeof(next));
                snprintf(where, sizeof(where), "%s", next);
                p = s ? s + 1 : p + strlen(p);
            }
            ngt_free_list(names);
            names = ngt_list(where);
        }
        const char *file = slash ? slash + 1 : e[i].rel, *hit = NULL;
        for (char **p = names; p && *p && !hit; p++)
            if (!strcasecmp(*p, file))
                hit = *p;
        ngt_join(e[i].path, sizeof(e[i].path), where, hit ? hit : file);
    }
    ngt_free_list(names);
}

/* the folder of path made; 0: there */
static int make_parent(const char *path)
{
    char d[NGT_PATH];
    snprintf(d, sizeof(d), "%s", path);
    char *s = strrchr(d, '/'), *b = strrchr(d, NGT_SEP);
    if (b > s)
        s = b;
    if (!s)
        return 0;
    *s = 0;
    return ngt_mkdirs(d);
}

static int write_records(const char *dir, const entry_t *e, int n, const records_t *picked, int picked_changed,
                         const char *tag)
{
    char path[NGT_PATH];
    size_t cap = 256 + (size_t)(n + picked->n) * (REL_MAX + 12), len = 0;
    char *b = (char *)malloc(cap);
    if (!b)
        return -1;
    len += (size_t)snprintf(b + len, cap - len, "%s",
                            "# ngoTool: the standard pictures on this card and their CRCs (the files the next set\n"
                            "# may replace; any other file is yours and is kept)\n");
    for (int i = 0; i < n; i++)
        if (e[i].action == ADD || e[i].action == UPDATE || e[i].action == CURRENT)
            len += (size_t)snprintf(b + len, cap - len, "%08x %s\n", (unsigned)e[i].crc, e[i].rel);
    find_ci(dir, "installed.txt", path, sizeof(path));
    int ok = ngt_write_whole(path, b, len) == 0;
    if (ok && picked_changed)
    {
        len = (size_t)snprintf(b, cap, "%s", "# ngoTool: the pictures you picked; the standard set does not replace them\n");
        for (int i = 0; i < picked->n; i++)
            if (!picked->r[i].seen)
                len += (size_t)snprintf(b + len, cap - len, "%s\n", picked->r[i].rel);
        find_ci(dir, "picked.txt", path, sizeof(path));
        ok = ngt_write_whole(path, b, len) == 0;
    }
    if (ok)
    {
        len = (size_t)snprintf(b, cap, "%s\n", tag);
        find_ci(dir, "release.txt", path, sizeof(path));
        ok = ngt_write_whole(path, b, len) == 0;
    }
    free(b);
    return ok ? 0 : -1;
}

int ngt_pictures_install(const char *card, const uint8_t *zip, size_t len, const char *tag, int replace_mine,
                         ngt_pic_report_t *rep, ngt_log_fn log, void *ctx, char *err, size_t errlen)
{
    memset(rep, 0, sizeof(*rep));
    ngt_stat_t st;
    if (ngt_stat(card, &st) != 0 || !st.dir)
        return fail(err, errlen, "%s: no such folder", card);
    mz_zip_archive z;
    memset(&z, 0, sizeof(z));
    if (!mz_zip_reader_init_mem(&z, zip, len, 0))
        return fail(err, errlen, "%s", "not a zip file");
    const unsigned count = mz_zip_reader_get_num_files(&z);
    entry_t *e = (entry_t *)calloc(count ? count : 1, sizeof(entry_t));
    records_t installed[SETS], picked[SETS];
    char dir[SETS][NGT_PATH], path[NGT_PATH];
    int n = 0, rc = -1, first[SETS + 1], picked_changed[SETS];
    memset(installed, 0, sizeof(installed));
    memset(picked, 0, sizeof(picked));
    memset(picked_changed, 0, sizeof(picked_changed));
    if (!e)
    {
        fail(err, errlen, "%s", "out of memory");
        goto done;
    }
    /* the sets' files */
    for (unsigned i = 0; i < count; i++)
    {
        mz_zip_archive_file_stat fs;
        if (!mz_zip_reader_file_stat(&z, i, &fs))
        {
            fail(err, errlen, "%s", "a broken zip file");
            goto done;
        }
        if (fs.m_is_directory)
            continue;
        const char *name = fs.m_filename;
        int set = -1;
        for (int k = 0; k < SETS && set < 0; k++)
            if (!strncasecmp(name, pic_sets[k].zip_dir, strlen(pic_sets[k].zip_dir)))
                set = k;
        const char *rel = set >= 0 ? name + strlen(pic_sets[set].zip_dir) : name;
        int own = 0;
        for (int k = 0; k < 3; k++)
            own |= set >= 0 && !strcasecmp(rel, own_records[k]);
        if (set < 0 || own)
        {
            rep->left_out++;
            continue;
        }
        if (!safe_rel(rel, pic_sets[set].loose))
        {
            fail(err, errlen, "not a picture set: it holds a name not taken (%s)", name);
            goto done;
        }
        if (!fs.m_is_supported || fs.m_is_encrypted || fs.m_uncomp_size > MAX_FILE || n == MAX_FILES)
        {
            fail(err, errlen, "not a picture set: %s is packed in a way not read, or too large", name);
            goto done;
        }
        e[n].index = i;
        e[n].set = set;
        snprintf(e[n].rel, sizeof(e[n].rel), "%s", rel);
        e[n].crc = fs.m_crc32;
        e[n].size = (uint32_t)fs.m_uncomp_size;
        n++;
    }
    if (!n)
    {
        fail(err, errlen, "%s", "not a picture set: the zip holds nothing in Metadata/neogeo/ or Metadata/neogeocd/");
        goto done;
    }
    qsort(e, (size_t)n, sizeof(*e), by_rel);
    /* each set's part of e[]: first[s] .. first[s + 1] - 1 */
    first[0] = 0;
    for (int s = 1, i = 0; s <= SETS; s++)
    {
        while (i < n && e[i].set < s)
            i++;
        first[s] = i;
    }
    rep->disc_files = first[DISC_SET + 1] - first[DISC_SET];
    /* what the card has; a set the zip does not hold is left as it is */
    uint64_t need = 64 * 1024;
    for (int s = 0; s < SETS; s++)
    {
        entry_t *es = e + first[s];
        const int ns = first[s + 1] - first[s];
        if (!ns)
            continue;
        set_dir(card, s, dir[s], sizeof(dir[s]));
        find_ci(dir[s], "installed.txt", path, sizeof(path));
        read_lines(path, installed_line, &installed[s]);
        find_ci(dir[s], "picked.txt", path, sizeof(path));
        read_lines(path, picked_line, &picked[s]);
        place_entries(dir[s], es, ns);
        for (int i = 0; i < ns; i++)
        {
            uint32_t crc;
            record_t *was = find_record(&installed[s], es[i].rel), *pick = find_record(&picked[s], es[i].rel);
            if (was)
                was->seen = 1;
            const int there = ngt_stat(es[i].path, &st) == 0, read = there && file_crc(es[i].path, &crc) == 0;
            if (!there)
                es[i].action = ADD;
            else if (read && crc == es[i].crc)
                es[i].action = CURRENT;
            else if (replace_mine || (read && !pick && was && was->crc == crc))
                es[i].action = UPDATE;
            else
                es[i].action = pick ? KEEP_PICKED : KEEP_MINE;
            if (pick && replace_mine && es[i].action == UPDATE)
                pick->seen = picked_changed[s] = 1; /* the standard one from now on */
            if (es[i].action == ADD || es[i].action == UPDATE)
                need += es[i].size;
        }
    }
    const uint64_t room = ngt_free_space(card);
    if (room != UINT64_MAX && room < need)
    {
        fail(err, errlen, "not enough free space (%u KB needed, %u KB free)", (unsigned)(need >> 10),
             (unsigned)(room >> 10));
        goto done;
    }
    /* the files */
    for (int i = 0; i < n; i++)
    {
        if (e[i].action == KEEP_PICKED || e[i].action == KEEP_MINE)
        {
            say(log, ctx, "kept, %s: %s", e[i].action == KEEP_PICKED ? "picked by you" : "your own", e[i].rel);
            rep->kept++;
            continue;
        }
        if (e[i].action == CURRENT)
        {
            rep->current++;
            continue;
        }
        size_t got = 0;
        void *data = mz_zip_reader_extract_to_heap(&z, e[i].index, &got, 0);
        const int ok = data && got == e[i].size && (uint32_t)mz_crc32(MZ_CRC32_INIT, (const uint8_t *)data, got) == e[i].crc;
        if (!ok)
        {
            mz_free(data);
            fail(err, errlen, "%s: broken in the zip", e[i].rel);
            goto done;
        }
        const int w = make_parent(e[i].path) == 0 && ngt_write_whole(e[i].path, data, got) == 0;
        mz_free(data);
        if (!w)
        {
            fail(err, errlen, "%s: cannot be written", e[i].path);
            goto done;
        }
        if (e[i].action == ADD)
            rep->added++;
        else
            rep->updated++;
    }
    for (int s = 0; s < SETS; s++)
    {
        const int ns = first[s + 1] - first[s];
        if (!ns)
            continue;
        /* the standard files the set no longer has, unchanged */
        for (int i = 0; i < installed[s].n; i++)
        {
            uint32_t crc;
            const record_t *r = &installed[s].r[i];
            if (r->seen || !safe_rel(r->rel, pic_sets[s].loose) || find_record(&picked[s], r->rel))
                continue;
            entry_t gone;
            memset(&gone, 0, sizeof(gone));
            snprintf(gone.rel, sizeof(gone.rel), "%s", r->rel);
            place_entries(dir[s], &gone, 1);
            if (file_crc(gone.path, &crc) == 0 && crc == r->crc && ngt_remove(gone.path) == 0)
            {
                say(log, ctx, "removed, no longer in the set: %s", r->rel);
                rep->removed++;
            }
        }
        if (write_records(dir[s], e + first[s], ns, &picked[s], picked_changed[s], tag) != 0)
        {
            fail(err, errlen, "%s: its records cannot be written", dir[s]);
            goto done;
        }
    }
    rc = 0;
done:
    mz_zip_reader_end(&z);
    free(e);
    for (int s = 0; s < SETS; s++)
    {
        free(installed[s].r);
        free(picked[s].r);
    }
    return rc;
}

/* --- The whole update ----------------------------------------------------------------------- */

int ngt_pictures_update(const char *card, const char *zip_path, const ngt_release_t *rel, int force,
                        int replace_mine, int (*progress)(void *, uint64_t, uint64_t), void *pctx, ngt_log_fn log,
                        void *ctx)
{
    char tag[32], disc_tag[32], err[512], dir[NGT_PATH];
    int files;
    ngt_pictures_card(card, tag, sizeof(tag), &files);
    set_dir(card, DISC_SET, dir, sizeof(dir));
    read_tag(dir, disc_tag, sizeof(disc_tag));
    if (!tag[0])
        say(log, ctx, "%s", "Standard pictures installed: none");
    else if (!strcmp(tag, NGT_LOCAL_TAG))
        say(log, ctx, "Standard pictures installed: from a zip file (%d files)", files);
    else
        say(log, ctx, "Standard pictures installed: %s (%d files)", tag, files);
    ngt_release_t latest;
    uint8_t *zip = NULL;
    size_t len = 0;
    const char *from = NGT_LOCAL_TAG;
    if (zip_path)
    {
        say(log, ctx, "From %s", zip_path);
        if (read_all(zip_path, MAX_ZIP, &zip, &len) != 0)
        {
            say(log, ctx, "%s: cannot be read", zip_path);
            return -1;
        }
    }
    else
    {
        if (!rel)
        {
            if (ngt_pictures_latest(&latest, err, sizeof(err)) != 0)
            {
                say(log, ctx, "%s", err);
                return -1;
            }
            rel = &latest;
        }
        say(log, ctx, "Newest release: %s (%s, %.1f MB)", rel->tag, rel->asset, rel->size / 1048576.0);
        /* a card with discs also needs the discs' pictures of that release
         * (an earlier ngoTool installed only the cartridges'; a release
         * before v0.2 has none, and is then downloaded again each time) */
        if (!force && !strcmp(tag, rel->tag) && (!strcmp(disc_tag, rel->tag) || !card_has_discs(card)))
        {
            say(log, ctx, "The pictures of %s are already installed.", rel->tag);
            return 0;
        }
        say(log, ctx, "Downloading %s of %s", rel->asset, rel->tag);
        int status;
        if (ngt_fetch(rel->url, MAX_ZIP, ZIP_TIMEOUT, progress, pctx, &zip, &len, &status, err, sizeof(err)) != 0)
        {
            say(log, ctx, "%s: %s", rel->asset, err);
            return -1;
        }
        if (len != rel->size)
        {
            say(log, ctx, "%s: %u bytes received, the release says %u", rel->asset, (unsigned)len,
                (unsigned)rel->size);
            free(zip);
            return -1;
        }
        from = rel->tag;
    }
    ngt_pic_report_t rep;
    const int r = ngt_pictures_install(card, zip, len, from, replace_mine, &rep, log, ctx, err, sizeof(err));
    free(zip);
    if (rep.left_out)
        say(log, ctx, "%d files of the zip left out (outside Metadata/neogeo/ and Metadata/neogeocd/)", rep.left_out);
    if (r != 0)
    {
        say(log, ctx, "%s", err);
        return -1;
    }
    say(log, ctx, "Pictures %s: %d added, %d updated, %d current, %d kept as yours, %d removed",
        strcmp(from, NGT_LOCAL_TAG) ? from : "from the zip file", rep.added, rep.updated, rep.current, rep.kept,
        rep.removed);
    if (rep.disc_files)
        say(log, ctx, "Of them %d of Neo Geo CD discs, in Metadata/neogeocd", rep.disc_files);
    return 1;
}

/* --- Pictures the user picks -------------------------------------------------------------- */

/* name's picture below the set's folder: images/128/<c>/<name>.555, in lower case */
static void picture_rel(const char *name, char *rel, size_t n)
{
    char low[32];
    size_t i = 0;
    for (; name[i] && i < sizeof(low) - 1; i++)
        low[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
    low[i] = 0;
    snprintf(rel, n, "images/128/%c/%s.555", low[0], low);
}

uint8_t *ngt_pictures_get(const char *card, const char *name, size_t *len)
{
    char dir[NGT_PATH];
    entry_t *e = (entry_t *)calloc(1, sizeof(entry_t));
    uint8_t *d = NULL;
    *len = 0;
    if (!e)
        return NULL;
    set_dir(card, 0, dir, sizeof(dir));
    picture_rel(name, e->rel, sizeof(e->rel));
    place_entries(dir, e, 1);
    if (read_all(e->path, MAX_FILE, &d, len) != 0)
        d = NULL;
    free(e);
    return d;
}

int ngt_pictures_pick(const char *card, char (*names)[16], int n, int own, const uint8_t *file, size_t len,
                      ngt_log_fn log, void *ctx, char *err, size_t errlen)
{
    ngt_stat_t st;
    if (ngt_stat(card, &st) != 0 || !st.dir)
        return fail(err, errlen, "%s: no such folder", card);
    if (n < 1 || own < 1)
        return fail(err, errlen, "%s", "no name to write the picture under");
    char dir[NGT_PATH], path[NGT_PATH];
    set_dir(card, 0, dir, sizeof(dir));
    entry_t *e = (entry_t *)calloc((size_t)n, sizeof(entry_t));
    if (!e)
        return fail(err, errlen, "%s", "out of memory");
    for (int i = 0; i < n; i++)
        picture_rel(names[i], e[i].rel, sizeof(e[i].rel));
    place_entries(dir, e, n);
    /* the game's picture before: its clones that show it get the new one */
    uint8_t *old = NULL;
    size_t old_len = 0;
    if (read_all(e[0].path, MAX_FILE, &old, &old_len) != 0)
        old = NULL;
    records_t picked = {0};
    find_ci(dir, "picked.txt", path, sizeof(path));
    read_lines(path, picked_line, &picked);
    int written = 0, failed = 0, added = 0;
    for (int i = 0; i < n && !failed; i++)
    {
        if (i >= own)
        {
            uint8_t *d = NULL;
            size_t l = 0;
            const int there = read_all(e[i].path, MAX_FILE, &d, &l) == 0;
            const int same = there && old && l == old_len && !memcmp(d, old, l);
            free(d);
            if (there && !same)
            {
                say(log, ctx, "kept, the clone's own: %s", e[i].rel);
                continue;
            }
        }
        if (make_parent(e[i].path) != 0 || ngt_write_whole(e[i].path, file, len) != 0)
        {
            fail(err, errlen, "%s: cannot be written", e[i].rel);
            failed = 1;
            break;
        }
        written++;
        say(log, ctx, i < own ? "picture written: %s" : "picture written for a clone: %s", e[i].rel);
        if (!find_record(&picked, e[i].rel))
        {
            add_record(&picked, e[i].rel, 0);
            added = 1;
        }
    }
    if (added)
    {
        /* the record, also when a file failed: those written are the user's */
        size_t cap = 128 + (size_t)picked.n * (REL_MAX + 2), l = 0;
        char *b = (char *)malloc(cap);
        if (b)
        {
            l = (size_t)snprintf(b, cap, "%s",
                                 "# ngoTool: the pictures you picked; the standard set does not replace them\n");
            for (int i = 0; i < picked.n; i++)
                l += (size_t)snprintf(b + l, cap - l, "%s\n", picked.r[i].rel);
        }
        find_ci(dir, "picked.txt", path, sizeof(path));
        if (!b || ngt_write_whole(path, b, l) != 0)
        {
            if (!failed)
                fail(err, errlen, "%s: its record cannot be written", "picked.txt");
            failed = 1;
        }
        free(b);
    }
    free(picked.r);
    free(old);
    free(e);
    return failed ? -1 : written;
}
