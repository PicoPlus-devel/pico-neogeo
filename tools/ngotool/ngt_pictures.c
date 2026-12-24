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
#include "ngt_convert.h"
#include "ngt_discs.h"
#include "ngt_online.h"
#include "ngt_picker.h"
#include "ngt_plat.h"
#include "ngt_released.h"

#define MAX_ZIP (64u << 20)        /* the set is 15 MB */
#define MAX_LIST (4u << 20)        /* the releases' list */
#define MAX_FILE (4u << 20)
#define MAX_FILES 4096
#define REL_MAX 320
#define LIST_TIMEOUT 15
#define ZIP_TIMEOUT 60

static const char *const own_records[] = {"release.txt", "installed.txt", "picked.txt", "online.txt"};
#define OWN_RECORDS ((int)(sizeof(own_records) / sizeof(own_records[0])))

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
    int kind; /* online.txt: ngt_online_kind_keys[] */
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
    r->kind = 0;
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

/* online.txt: "<CRC> <kind> <path>" */
static void online_line(void *arg, char *s)
{
    records_t *rs = (records_t *)arg;
    char *end;
    const unsigned long crc = strtoul(s, &end, 16);
    if (end != s + 8 || *end != ' ')
        return;
    for (int k = 0; k < NGT_ONLINE_KINDS; k++)
    {
        const size_t l = strlen(ngt_online_kind_keys[k]);
        if (!strncmp(end + 1, ngt_online_kind_keys[k], l) && end[1 + l] == ' ' && end[2 + l])
        {
            const int before = rs->n;
            add_record(rs, end + 2 + l, (uint32_t)crc);
            if (rs->n > before)
                rs->r[rs->n - 1].kind = k;
            return;
        }
    }
}

static record_t *find_record(const records_t *rs, const char *rel)
{
    for (int i = 0; i < rs->n; i++)
        if (!strcasecmp(rs->r[i].rel, rel))
            return &rs->r[i];
    return NULL;
}

/* a file of an earlier release's set, by its path and CRC: standard on a card
 * without records too (unpacked by hand or by updateAll) */
static int is_released(int set, const char *rel, uint32_t crc)
{
    const char *dir = pic_sets[set].card_dir;
    const size_t l = strlen(dir);
    for (int i = 0; i < NGT_RELEASED_COUNT; i++)
        if (ngt_released[i].crc == crc && !strncasecmp(ngt_released[i].path, dir, l) &&
            ngt_released[i].path[l] == '/' && !strcasecmp(ngt_released[i].path + l + 1, rel))
            return 1;
    return 0;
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

int ngt_release_newer(const char *tag, const char *than)
{
    unsigned a[3], b[3];
    return tag_key(tag, a) && tag_key(than, b) && key_cmp(a, b) > 0;
}

int ngt_release_latest(const char *asset_name, ngt_release_t *rel, int *http, char *err, size_t errlen)
{
    const char *list_url = getenv("NGT_RELEASES");
    if (!list_url || !*list_url)
        list_url = NGT_RELEASES_URL;
    memset(rel, 0, sizeof(*rel));
    uint8_t *text;
    size_t len;
    int status;
    char why[256];
    const int r_list = ngt_fetch(list_url, MAX_LIST, LIST_TIMEOUT, NULL, NULL, &text, &len, &status, why, sizeof(why));
    if (http)
        *http = status;
    if (r_list != 0)
    {
        if (status == 404)
            return fail(err, errlen, "the releases cannot be read (HTTP 404: the repository is private or gone)");
        if (status == 403 || status == 429)
            return fail(err, errlen, "GitHub refuses more questions for now (HTTP %d; it answers 60 an hour): "
                                     "try again later", status);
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

int ngt_pictures_latest(ngt_release_t *rel, char *err, size_t errlen)
{
    const char *asset_name = getenv("NGT_ASSET");
    int status;
    char why[512];
    if (ngt_release_latest(asset_name && *asset_name ? asset_name : NGT_PICTURES_ASSET, rel, &status, why,
                           sizeof(why)) == 0)
        return 0;
    return fail(err, errlen, "%s%s", why, status == 404                    ? ": install from a zip file instead"
                                          : status == 403 || status == 429 ? ", or install from a zip file"
                                                                           : "");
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

/* The room files take that are written one after another, sorted by path */
typedef struct
{
    ngt_disk_t disk;
    ngt_need_t need;
    char parent[NGT_PATH]; /* the last file's folder */
    int64_t extra;         /* the largest file, for a moment there beside the one it replaces */
    int64_t records;       /* ngoTool's own files */
} room_t;

/* dir: the folder path is in; 0: path has none */
static int folder_of(char *dir, size_t n, const char *path)
{
    snprintf(dir, n, "%s", path);
    char *s = strrchr(dir, '/'), *b = strrchr(dir, NGT_SEP);
    if (b > s)
        s = b;
    if (!s)
        return 0;
    *s = 0;
    return dir[0] != 0;
}

static void add_room(room_t *r, const char *path, uint64_t size)
{
    ngt_stat_t st;
    char dir[NGT_PATH], up[NGT_PATH];
    int64_t room = ngt_on_disk(&r->disk, size);
    if (room > r->extra)
        r->extra = room;
    if (ngt_stat(path, &st) == 0 && !st.dir)
        room -= ngt_on_disk(&r->disk, st.size);
    /* the folders not there yet; those the last file is in too are counted already */
    int more = folder_of(dir, sizeof(dir), path);
    if (more && strcmp(dir, r->parent))
    {
        snprintf(up, sizeof(up), "%s", dir);
        while (more)
        {
            const size_t l = strlen(up);
            if ((!strncmp(r->parent, up, l) && (!r->parent[l] || r->parent[l] == '/' || r->parent[l] == NGT_SEP)) ||
                ngt_stat(up, &st) == 0)
                break;
            room += r->disk.cluster;
            char at[NGT_PATH];
            snprintf(at, sizeof(at), "%s", up);
            more = folder_of(up, sizeof(up), at);
        }
        snprintf(r->parent, sizeof(r->parent), "%s", dir);
    }
    ngt_need_add(&r->need, room);
}

/* a set's records: one of this many bytes, two small ones */
static void add_records(room_t *r, uint64_t bytes)
{
    r->records += ngt_on_disk(&r->disk, bytes + 256) + 2 * (int64_t)r->disk.cluster;
}

/* 0: there is room, or that is not known; -1: not (err) */
static int check_room(const room_t *r, char *err, size_t errlen)
{
    if (!r->need.n || r->disk.free == UINT64_MAX)
        return 0;
    const uint64_t all = ngt_need_total(&r->need, &r->disk) + (uint64_t)(r->extra + r->records);
    if (r->disk.free >= all)
        return 0;
    return fail(err, errlen, "not enough free space: %u MB needed, %u MB free", (unsigned)((all + (1u << 20) - 1) >> 20),
                (unsigned)(r->disk.free >> 20));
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
    records_t installed[SETS], picked[SETS], online[SETS];
    char dir[SETS][NGT_PATH], path[NGT_PATH];
    int n = 0, rc = -1, first[SETS + 1], picked_changed[SETS];
    memset(installed, 0, sizeof(installed));
    memset(picked, 0, sizeof(picked));
    memset(online, 0, sizeof(online));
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
        for (int k = 0; k < OWN_RECORDS; k++)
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
    room_t room;
    memset(&room, 0, sizeof(room));
    ngt_disk(card, &room.disk);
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
        find_ci(dir[s], "online.txt", path, sizeof(path));
        read_lines(path, online_line, &online[s]);
        place_entries(dir[s], es, ns);
        uint64_t record = 0;
        for (int i = 0; i < ns; i++)
            record += strlen(es[i].rel) + 10;
        add_records(&room, record);
        for (int i = 0; i < ns; i++)
        {
            uint32_t crc;
            record_t *was = find_record(&installed[s], es[i].rel), *pick = find_record(&picked[s], es[i].rel);
            const record_t *web = find_record(&online[s], es[i].rel);
            if (was)
                was->seen = 1;
            const int there = ngt_stat(es[i].path, &st) == 0, read = there && file_crc(es[i].path, &crc) == 0;
            if (!there)
                es[i].action = ADD;
            else if (read && crc == es[i].crc)
                es[i].action = CURRENT;
            else if (replace_mine || (read && !pick && was && was->crc == crc))
                es[i].action = UPDATE;
            else if (read && !pick && !(web && web->crc == crc) && is_released(s, es[i].rel, crc))
                es[i].action = UPDATE;
            else
                es[i].action = pick ? KEEP_PICKED : KEEP_MINE;
            if (pick && replace_mine) /* also when it is the standard one already */
                pick->seen = picked_changed[s] = 1; /* the standard one from now on */
            if (es[i].action == ADD || es[i].action == UPDATE)
                add_room(&room, es[i].path, es[i].size);
        }
    }
    if (check_room(&room, err, errlen) != 0)
        goto done;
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
        free(online[s].r);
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

const char *const ngt_picture_folder[3] = {"128", "ingame", "boxart"};

/* name's picture of that kind below the set's folder: images/<its folder>/<c>/<name>.555, in lower case */
static void picture_rel(const char *name, int kind, char *rel, size_t n)
{
    char low[32];
    size_t i = 0;
    for (; name[i] && i < sizeof(low) - 1; i++)
        low[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
    low[i] = 0;
    snprintf(rel, n, "images/%s/%c/%s.555", ngt_picture_folder[kind], low[0], low);
}

/* a disc's: images/<its folder>/<its first character, lower case>/<name>.555 */
static void disc_rel(const char *name, int kind, char *rel, size_t n)
{
    const unsigned char c = (unsigned char)name[0];
    snprintf(rel, n, "images/%s/%c/%s.555", ngt_picture_folder[kind], c >= 'A' && c <= 'Z' ? c + 32 : c, name);
}

uint8_t *ngt_pictures_get(const char *card, const char *name, int disc, int kind, size_t *len)
{
    char dir[NGT_PATH];
    entry_t *e = (entry_t *)calloc(1, sizeof(entry_t));
    uint8_t *d = NULL;
    *len = 0;
    if (!e)
        return NULL;
    set_dir(card, disc ? DISC_SET : 0, dir, sizeof(dir));
    if (disc)
        disc_rel(name, kind, e->rel, sizeof(e->rel));
    else
        picture_rel(name, kind, e->rel, sizeof(e->rel));
    place_entries(dir, e, 1);
    if (read_all(e->path, MAX_FILE, &d, len) != 0)
        d = NULL;
    free(e);
    return d;
}

/* the picture under e[0 .. own-1].rel, and under the clones' e[own .. n-1].rel */
static int pick(const char *card, int set, entry_t *e, int n, int own, int kind, const uint8_t *file, size_t len,
                ngt_log_fn log, void *ctx, char *err, size_t errlen)
{
    ngt_stat_t st;
    if (ngt_stat(card, &st) != 0 || !st.dir)
        return fail(err, errlen, "%s: no such folder", card);
    char dir[NGT_PATH], path[NGT_PATH];
    set_dir(card, set, dir, sizeof(dir));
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
            if (!there && kind != NGT_ONLINE_TITLE)
                continue; /* the board shows its parent's */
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
    return failed ? -1 : written;
}

int ngt_pictures_pick(const char *card, char (*names)[16], int n, int own, int kind, const uint8_t *file, size_t len,
                      ngt_log_fn log, void *ctx, char *err, size_t errlen)
{
    if (n < 1 || own < 1)
        return fail(err, errlen, "%s", "no name to write the picture under");
    entry_t *e = (entry_t *)calloc((size_t)n, sizeof(entry_t));
    if (!e)
        return fail(err, errlen, "%s", "out of memory");
    for (int i = 0; i < n; i++)
        picture_rel(names[i], kind, e[i].rel, sizeof(e[i].rel));
    const int r = pick(card, 0, e, n, own, kind, file, len, log, ctx, err, errlen);
    free(e);
    return r;
}

int ngt_pictures_pick_disc(const char *card, const char *disc, int kind, const uint8_t *file, size_t len,
                           ngt_log_fn log, void *ctx, char *err, size_t errlen)
{
    entry_t *e = (entry_t *)calloc(1, sizeof(entry_t));
    if (!e)
        return fail(err, errlen, "%s", "out of memory");
    disc_rel(disc, kind, e->rel, sizeof(e->rel));
    const int r = safe_rel(e->rel, 1) ? pick(card, DISC_SET, e, 1, 1, kind, file, len, log, ctx, err, errlen)
                                      : fail(err, errlen, "%s: a card's folder cannot hold this name", disc);
    free(e);
    return r;
}

/* --- Online pictures for every game of a card ------------------------------------------- */

enum
{
    O_WRITE, /* no picture, or any picture with all */
    O_HAS    /* a picture of its own, kept (not all) */
};

typedef struct
{
    const char *name; /* the set, or the disc's name */
    int disc;
} online_item_t;

typedef struct
{
    const char *src; /* the picture's name in ngt_online_names.h: the same name (and table), the same picture */
    int disc;        /* of the Neo Geo CD's table */
    uint8_t *file;   /* as the card holds it, NGT_PIC_FILE bytes */
} online_cache_t;

static int push_entry(entry_t **e, int *n, int *cap, int set, const char *rel, int item)
{
    if (*n == *cap)
    {
        const int c = *cap ? 2 * *cap : 256;
        entry_t *g = (entry_t *)realloc(*e, (size_t)c * sizeof(entry_t));
        if (!g)
            return -1;
        *e = g;
        *cap = c;
    }
    entry_t *x = &(*e)[(*n)++];
    memset(x, 0, sizeof(*x));
    x->set = set;
    x->index = (unsigned)item;
    snprintf(x->rel, sizeof(x->rel), "%s", rel);
    return 0;
}

static int write_online(const char *dir, const records_t *rs)
{
    char path[NGT_PATH];
    size_t cap = 256 + (size_t)rs->n * (REL_MAX + 24), len = 0;
    char *b = (char *)malloc(cap);
    if (!b)
        return -1;
    len += (size_t)snprintf(b + len, cap - len, "%s",
                            "# ngoTool: the pictures it wrote from libretro-thumbnails (github.com/libretro-thumbnails),\n"
                            "# their CRCs and kinds (the next run may replace them; the standard set keeps them)\n");
    for (int i = 0; i < rs->n; i++)
        len += (size_t)snprintf(b + len, cap - len, "%08x %s %s\n", (unsigned)rs->r[i].crc,
                                ngt_online_kind_keys[rs->r[i].kind], rs->r[i].rel);
    find_ci(dir, "online.txt", path, sizeof(path));
    const int r = make_parent(path) == 0 && ngt_write_whole(path, b, len) == 0 ? 0 : -1;
    free(b);
    return r;
}

int ngt_pictures_online(const char *root, int in_folder, int kind, int all, int (*progress)(void *, int, int),
                        void *pctx, ngt_online_report_t *rep, ngt_log_fn log, void *ctx, char *err, size_t errlen)
{
    memset(rep, 0, sizeof(*rep));
    ngt_stat_t st;
    if (kind < 0 || kind >= NGT_ONLINE_KINDS)
        return fail(err, errlen, "%s", "no such kind of picture");
    if (ngt_stat(root, &st) != 0 || !st.dir)
        return fail(err, errlen, "%s: no such folder", root);
    char games[NGT_PATH], discs[NGT_PATH];
    if (in_folder)
    {
        snprintf(games, sizeof(games), "%s", root);
        snprintf(discs, sizeof(discs), "%s", root);
    }
    else
    {
        char roms[NGT_PATH];
        find_ci(root, "roms", roms, sizeof(roms));
        find_ci(roms, "neogeo", games, sizeof(games));
        find_ci(roms, "neogeocd", discs, sizeof(discs));
    }
    ngt_list_t list;
    ngt_disc_list_t dl;
    memset(&list, 0, sizeof(list));
    memset(&dl, 0, sizeof(dl));
    if (ngt_stat(games, &st) == 0 && st.dir)
    {
        const char *src[1] = {games};
        ngt_gather(src, 1, &list, NULL, NULL);
    }
    if (ngt_stat(discs, &st) == 0 && st.dir)
        ngt_disc_scan(discs, &dl, NULL, NULL);

    /* each game's pictures: a cartridge's under each of its own names, a disc's (one the board
     * lists: a sheet loose or in a folder, not a zip) under its sheet's name */
    int ni = list.n;
    online_item_t *it = (online_item_t *)calloc((size_t)(list.n + dl.n) + 1, sizeof(*it));
    online_cache_t *cache = (online_cache_t *)calloc((size_t)(list.n + dl.n) + 1, sizeof(*cache));
    uint16_t *pic = (uint16_t *)malloc(sizeof(uint16_t) * NGT_PIC_W * NGT_PIC_H);
    uint8_t *file = (uint8_t *)malloc(NGT_PIC_FILE);
    entry_t *e = NULL;
    int ne = 0, cap = 0, ncache = 0, ret = 0;
    records_t online[SETS];
    int changed[SETS] = {0};
    char dir[SETS][NGT_PATH], rel[REL_MAX];
    memset(online, 0, sizeof(online));
    if (!it || !cache || !pic || !file)
    {
        ret = fail(err, errlen, "%s", "out of memory");
        goto done;
    }
    for (int i = 0; i < list.n && !ret; i++)
    {
        const ngt_game_t *g = &list.g[i];
        char names[16][16];
        int own = 0;
        ngt_picture_names(g->id, g->set, 0, names, 16, &own);
        it[i].name = g->set;
        for (int k = 0; k < own && !ret; k++)
        {
            picture_rel(names[k], kind, rel, sizeof(rel));
            if (safe_rel(rel, 0) && push_entry(&e, &ne, &cap, 0, rel, i) != 0)
                ret = fail(err, errlen, "%s", "out of memory");
        }
    }
    for (int i = 0; i < dl.n && !ret; i++)
    {
        if (dl.d[i].form == NGT_DISC_ZIP)
            continue;
        it[ni].name = dl.d[i].name;
        it[ni].disc = 1;
        disc_rel(dl.d[i].name, kind, rel, sizeof(rel));
        if (safe_rel(rel, 1) && push_entry(&e, &ne, &cap, DISC_SET, rel, ni) != 0)
            ret = fail(err, errlen, "%s", "out of memory");
        ni++;
    }
    rep->games = ni;
    if (ret)
        goto done;

    /* what each file is */
    if (ne)
        qsort(e, (size_t)ne, sizeof(*e), by_rel);
    for (int s = 0, a = 0; s < SETS; s++)
    {
        char path[NGT_PATH];
        set_dir(root, s, dir[s], sizeof(dir[s]));
        find_ci(dir[s], "online.txt", path, sizeof(path));
        read_lines(path, online_line, &online[s]);
        int b = a;
        while (b < ne && e[b].set == s)
            b++;
        place_entries(dir[s], e + a, b - a);
        for (int i = a; i < b; i++)
            e[i].action = all || ngt_stat(e[i].path, &st) != 0 ? O_WRITE : O_HAS;
        a = b;
    }

    /* room for those there are */
    room_t room;
    uint64_t record[SETS] = {0};
    memset(&room, 0, sizeof(room));
    ngt_disk(root, &room.disk);
    for (int i = 0; i < ne; i++)
    {
        const online_item_t *o = &it[e[i].index];
        record[e[i].set] += strlen(e[i].rel) + 20;
        if (e[i].action == O_WRITE && (o->disc ? ngt_online_disc(o->name, kind) : ngt_online_name(o->name, kind)))
            add_room(&room, e[i].path, NGT_PIC_FILE);
    }
    for (int s = 0; s < SETS; s++)
        if (record[s])
            add_records(&room, record[s]);
    if (check_room(&room, err, errlen) != 0)
    {
        ret = -1;
        goto done;
    }

    for (int k = 0; k < ni; k++)
    {
        if (progress && progress(pctx, k, ni))
        {
            ret = 1;
            break;
        }
        int write = 0;
        for (int i = 0; i < ne; i++)
            write += e[i].index == (unsigned)k && e[i].action == O_WRITE;
        const char *label = it[k].name;
        if (!write)
        {
            rep->kept++;
            continue;
        }
        const char *src = it[k].disc ? ngt_online_disc(label, kind) : ngt_online_name(label, kind);
        int c = 0;
        while (c < ncache && (!src || cache[c].disc != it[k].disc || strcmp(cache[c].src, src)))
            c++;
        if (src && c == ncache)
        {
            char why[256];
            const int r = it[k].disc ? ngt_online_get_disc(label, kind, pic, NULL, NULL, NULL, why, sizeof(why))
                                     : ngt_online_get(label, kind, pic, NULL, NULL, NULL, why, sizeof(why));
            if (r < 0)
            {
                ret = fail(err, errlen, "%s: %s", label, why);
                break;
            }
            uint8_t *f = r == 0 ? (uint8_t *)malloc(NGT_PIC_FILE) : NULL;
            if (r == 0 && !f)
            {
                ret = fail(err, errlen, "%s", "out of memory");
                break;
            }
            if (f)
                ngt_pic_file(pic, f);
            cache[ncache].src = src;
            cache[ncache].disc = it[k].disc;
            cache[ncache++].file = f; /* NULL: not there after all */
        }
        if (!src || !cache[c].file)
        {
            rep->none++;
            say(log, ctx, "%s: libretro-thumbnails has no %s of it", label, ngt_online_kind_words[kind]);
            continue;
        }
        memcpy(file, cache[c].file, NGT_PIC_FILE);
        const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, file, NGT_PIC_FILE);
        int ok = 1;
        for (int i = 0; i < ne; i++)
        {
            if (e[i].index != (unsigned)k || e[i].action != O_WRITE)
                continue;
            if (make_parent(e[i].path) != 0 || ngt_write_whole(e[i].path, file, NGT_PIC_FILE) != 0)
            {
                say(log, ctx, "%s: %s cannot be written", label, e[i].rel);
                ok = 0;
                continue;
            }
            record_t *r = find_record(&online[e[i].set], e[i].rel);
            if (!r)
            {
                add_record(&online[e[i].set], e[i].rel, crc);
                r = find_record(&online[e[i].set], e[i].rel);
            }
            if (r)
            {
                r->crc = crc;
                r->kind = kind;
            }
            changed[e[i].set] = 1;
        }
        if (ok)
        {
            rep->written++;
            say(log, ctx, "%s: %s written", label, ngt_online_kind_words[kind]);
        }
        else
            rep->failed++;
    }
    if (!ret && progress)
        progress(pctx, ni, ni);
    for (int s = 0; s < SETS; s++)
        if (changed[s] && write_online(dir[s], &online[s]) != 0 && ret != -1)
            ret = fail(err, errlen, "%s", "online.txt, the record of the pictures written, cannot be written");

done:
    for (int s = 0; s < SETS; s++)
        free(online[s].r);
    for (int c = 0; c < ncache; c++)
        free(cache[c].file);
    free(cache);
    free(e);
    free(file);
    free(pic);
    free(it);
    ngt_list_free(&list);
    ngt_disc_list_free(&dl);
    return ret;
}
