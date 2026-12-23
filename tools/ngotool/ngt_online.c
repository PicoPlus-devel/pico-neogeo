/*
 * Online pictures for the pick window: see ngt_online.h.
 */
#include "ngt_online.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ngt_online_names.h"
#include "ngt_picker.h"
#include "ngt_pictures.h"
#include "ngt_png.h"

#define MAX_PNG (16u << 20) /* bytes a picture, at most */
#define TIMEOUT 30          /* seconds */

const char *const ngt_online_kind_names[NGT_ONLINE_KINDS] = {"Title screen", "In-game", "Box art"};
const char *const ngt_online_kind_keys[NGT_ONLINE_KINDS] = {"title", "ingame", "boxart"};
const char *const ngt_online_kind_words[NGT_ONLINE_KINDS] = {"title screen", "in-game picture", "box art"};
const char *const ngt_online_kind_plural[NGT_ONLINE_KINDS] = {"title screens", "in-game pictures", "box art"};
static const char *const folders[NGT_ONLINE_KINDS] = {"Named_Titles", "Named_Snaps", "Named_Boxarts"};

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return -1;
}

static int name_cmp(const void *key, const void *e)
{
    return strcmp((const char *)key, ((const ngt_online_name_t *)e)->set);
}

static const ngt_online_name_t *find(const char *set)
{
    return set ? (const ngt_online_name_t *)bsearch(set, ngt_online_names, NGT_ONLINE_COUNT,
                                                    sizeof(ngt_online_name_t), name_cmp)
               : NULL;
}

unsigned ngt_online_kinds(const char *set)
{
    const ngt_online_name_t *n = find(set);
    unsigned k = 0;
    for (int i = 0; n && i < NGT_ONLINE_KINDS; i++)
        if (n->name[i])
            k |= 1u << i;
    return k;
}

const char *ngt_online_name(const char *set, int kind)
{
    const ngt_online_name_t *n = find(set);
    return n && kind >= 0 && kind < NGT_ONLINE_KINDS ? n->name[kind] : NULL;
}

/* --- The Neo Geo CD's discs ----------------------------------------------- */

static int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

/* a and b, the first n bytes (n < 0: all), the same but for the case of A-Z */
static int same_ci(const char *a, const char *b, long n)
{
    for (long i = 0; n < 0 || i < n; i++)
    {
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i]))
            return 0;
        if (!a[i])
            return 1;
    }
    return 1;
}

/* s's title: its length to its first " (" */
static size_t title_len(const char *s)
{
    const char *b = strstr(s, " (");
    return b ? (size_t)(b - s) : strlen(s);
}

/* s's region: its first brackets' text, after its title ("" none), lower case, into out */
static void region(const char *s, char *out, size_t n)
{
    const char *b = strstr(s, " (");
    size_t l = 0;
    if (b)
        for (b += 2; *b && *b != ')' && l + 1 < n; b++)
            out[l++] = (char)lower((unsigned char)*b);
    out[l] = 0;
}

const char *ngt_online_disc(const char *disc, int kind)
{
    static const char *const order[] = {"world", "usa", "export", "europe", "japan"};
    if (!disc || kind < 0 || kind >= NGT_ONLINE_KINDS)
        return NULL;
    char f[512];
    size_t l = 0;
    for (; disc[l] && l + 1 < sizeof(f); l++)
        f[l] = strchr("&*/:`<>?\\|\"", disc[l]) ? '_' : disc[l];
    f[l] = 0;
    const unsigned bit = 1u << kind;
    for (int i = 0; i < NGT_ONLINE_DISC_COUNT; i++)
        if ((ngt_online_discs[i].kinds & bit) && !strcmp(ngt_online_discs[i].name, f))
            return ngt_online_discs[i].name;
    for (int i = 0; i < NGT_ONLINE_DISC_COUNT; i++)
        if ((ngt_online_discs[i].kinds & bit) && same_ci(ngt_online_discs[i].name, f, -1))
            return ngt_online_discs[i].name;
    const size_t tl = title_len(f);
    char want[128], has[128];
    region(f, want, sizeof(want));
    int best = -1, best_score = 99;
    for (int i = 0; i < NGT_ONLINE_DISC_COUNT; i++)
    {
        const char *n = ngt_online_discs[i].name;
        if (!(ngt_online_discs[i].kinds & bit) || title_len(n) != tl || !same_ci(n, f, (long)tl))
            continue;
        region(n, has, sizeof(has));
        int score = 6;
        if (want[0] && !strcmp(want, has))
            score = 0;
        else
            for (int k = 0; k < 5 && score == 6; k++)
                if (strstr(has, order[k]))
                    score = 1 + k;
        if (score < best_score)
            best = i, best_score = score;
    }
    if (best >= 0)
        return ngt_online_discs[best].name;
    for (int a = 0; a < NGT_ONLINE_ALSO_COUNT; a++)
        for (int i = 0; i < NGT_ONLINE_DISC_COUNT && same_ci(ngt_online_disc_also[a].disc, f, -1); i++)
            if ((ngt_online_discs[i].kinds & bit) && !strcmp(ngt_online_discs[i].name, ngt_online_disc_also[a].name))
                return ngt_online_discs[i].name;
    return NULL;
}

static int is_web(const char *s)
{
    return !strncmp(s, "https://", 8) || !strncmp(s, "http://", 7);
}

/* where kind's picture named name is: raw.githubusercontent.com at the commit
 * the table was made from, the name percent-encoded; or the folder the
 * environment's env names. 0: too long */
static int where(const char *env, const char *repo, const char *name, int kind, char *url, size_t size)
{
    const char *base = getenv(env);
    char web_base[256];
    if (!base || !*base)
    {
        snprintf(web_base, sizeof(web_base), "https://raw.githubusercontent.com/libretro-thumbnails/%s", repo);
        base = web_base;
    }
    const int web = is_web(base);
    int n = snprintf(url, size, "%s/%s/", base, folders[kind]);
    for (const unsigned char *c = (const unsigned char *)name; *c && n > 0 && (size_t)n + 4 < size; c++)
        n += !web || (*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') ||
                     strchr("-_.~", *c)
                 ? snprintf(url + n, size - (size_t)n, "%c", *c)
                 : snprintf(url + n, size - (size_t)n, "%%%02X", *c);
    if (n <= 0 || (size_t)n + 5 >= size)
        return 0;
    snprintf(url + n, size - (size_t)n, "%s", ".png");
    return 1;
}

/* name's kind picture, from env's folder or repo (repository/commit) */
static int get(const char *env, const char *repo, const char *name, int kind, uint16_t *pic, uint16_t *shown,
               int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen)
{
    if (kind < 0 || kind >= NGT_ONLINE_KINDS || !name)
        return 1;
    char url[1024];
    if (!where(env, repo, name, kind, url, sizeof(url)))
        return fail(err, errlen, "%s: the name is too long", name);
    uint8_t *data;
    size_t len;
    int status;
    char why[256];
    if (ngt_fetch(url, MAX_PNG, TIMEOUT, progress, ctx, &data, &len, &status, why, sizeof(why)) != 0)
    {
        if (status == 404)
            return 1;
        if (!is_web(url))
        {
            FILE *f = fopen(url, "rb");
            if (!f)
                return 1;
            fclose(f);
        }
        return fail(err, errlen, "%s", why);
    }
    int w, h;
    uint8_t *rgb = ngt_png_decode(data, len, &w, &h, why, sizeof(why));
    free(data);
    if (!rgb)
        return fail(err, errlen, "not a picture ngoTool reads: %s", why);
    if (kind == NGT_ONLINE_BOXART)
    {
        ngt_png_fit(rgb, w, h, pic, NGT_PIC_W, NGT_PIC_H);
        if (shown)
            ngt_png_fit(rgb, w, h, shown, NGT_SHOWN_W, NGT_SHOWN_H);
    }
    else
    {
        ngt_png_screen(rgb, w, h, pic, NGT_PIC_W, NGT_PIC_H);
        if (shown)
            ngt_png_screen(rgb, w, h, shown, NGT_SHOWN_W, NGT_SHOWN_H);
    }
    free(rgb);
    return 0;
}

int ngt_online_get(const char *set, int kind, uint16_t *pic, uint16_t *shown,
                   int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen)
{
    return get("NGT_LIBRETRO", NGT_ONLINE_REPO "/" NGT_ONLINE_COMMIT, ngt_online_name(set, kind), kind, pic, shown,
               progress, ctx, err, errlen);
}

int ngt_online_get_disc(const char *disc, int kind, uint16_t *pic, uint16_t *shown,
                        int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen)
{
    return get("NGT_LIBRETRO_CD", NGT_ONLINE_CD_REPO "/" NGT_ONLINE_CD_COMMIT, ngt_online_disc(disc, kind), kind,
               pic, shown, progress, ctx, err, errlen);
}
