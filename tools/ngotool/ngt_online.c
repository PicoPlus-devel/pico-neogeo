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

static int is_web(const char *s)
{
    return !strncmp(s, "https://", 8) || !strncmp(s, "http://", 7);
}

/* where kind's picture named name is: raw.githubusercontent.com at the commit
 * the table was made from, the name percent-encoded; or NGT_LIBRETRO's
 * folder. 0: too long */
static int where(const char *name, int kind, char *url, size_t size)
{
    const char *base = getenv("NGT_LIBRETRO");
    if (!base || !*base)
        base = "https://raw.githubusercontent.com/libretro-thumbnails/" NGT_ONLINE_REPO "/" NGT_ONLINE_COMMIT;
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

int ngt_online_get(const char *set, int kind, uint16_t *pic, uint16_t *shown,
                   int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen)
{
    const ngt_online_name_t *n = find(set);
    if (kind < 0 || kind >= NGT_ONLINE_KINDS || !n || !n->name[kind])
        return 1;
    char url[1024];
    if (!where(n->name[kind], kind, url, sizeof(url)))
        return fail(err, errlen, "%s: the name is too long", n->name[kind]);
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
        ngt_png_fit(rgb, w, h, shown, NGT_SHOWN_W, NGT_SHOWN_H);
    }
    else
    {
        ngt_png_screen(rgb, w, h, pic, NGT_PIC_W, NGT_PIC_H);
        ngt_png_screen(rgb, w, h, shown, NGT_SHOWN_W, NGT_SHOWN_H);
    }
    free(rgb);
    return 0;
}
