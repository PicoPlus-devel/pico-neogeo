/*
 * pagesim - the paging study's simulator (phase 5): how a game whose sprite
 * graphics do not fit the board would play with them paged in from the SD
 * card, from the traces ng_host --trace writes (the tiles each frame drew,
 * foresaw at the picture's first line, and foresaw with a margin).
 *
 * The model, per frame:
 *  - the graphics are stored on the card in pages of P bytes, in a layout
 *    (the original order, or tiles reordered / made unique, see LAYOUTS);
 *  - a static share of the pages is in flash (copied at the game's start),
 *    the rest are paged into a cache in PSRAM (least recently used first
 *    out; the pages of this frame are never evicted);
 *  - at the picture's first line the pages of the foreseen tiles must be in:
 *    when one is not, the machine holds (the last picture stays) until the
 *    missing pages are read: per run of consecutive pages the card's access
 *    time and the run's bytes at its rate;
 *  - tiles drawn that were not foreseen (writes while the picture is shown)
 *    and are not in are drawn transparent (a pop-in) and read in the
 *    background;
 *  - in the background, as far as the card's spare time in a frame goes, the
 *    pop-ins' pages and then the margin's pages missing are read.
 *
 * Usage:
 *   pagesim TEST.ngt [--train TRAIN.ngt] [--crom FILE] [--flash KB]
 *           [--cache KB] [--page KB] [--card spi|sdio12|sdio20]
 *           [--layout orig|hotpages|hot|dedup|deduphot] [--no-margin]
 *           [--fill MBps] [--csv] [--sweep]
 * --fill: the rate pages go into PSRAM (the copy from the landing buffer),
 * reads go at the lower of it and the card's rate (default 16 MB/s).
 * --slack MS: a hold up to this long costs no picture (the frame still
 * starts in time to be drawn; default 6 ms); a longer one shows the last
 * picture again for ceil((hold - slack) / 16.7 ms) frames (a stall).
 * Build: gcc -O2 -o hosttest/pagesim hosttest/pagesim.c
 * --sweep runs the grid of the report (page sizes x caches x cards x
 * layouts) and prints a CSV line per configuration.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TILE_BYTES 128u
#define FRAME_MS (1000.0 / 60.0)
#define SETS 3 /* as ng.h: 0 drawn, 1 foreseen, 2 foreseen with a margin */
#define S_DRAWN 0
#define S_SEEN 1
#define S_MARGIN 2
#define STARTUP_FRAMES 600 /* the game's first 10 s: its start, reported apart */

/* --- The trace -------------------------------------------------------------------- */

typedef struct
{
    uint32_t c_size, margin;
    uint32_t frames;
    /* per frame and set: the offset of its deltas in d[] and their counts */
    uint32_t *off;                /* frames * SETS */
    uint32_t *na, *nd;            /* frames * SETS */
    uint32_t *d;                  /* the deltas, added then gone */
    size_t nd_total;
} trace_t;

static int load_trace(const char *path, trace_t *t)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        perror(path);
        return 0;
    }
    uint32_t hdr[3];
    if (fread(hdr, 4, 3, f) != 3 || hdr[0] != 0x3254474eu)
    {
        fprintf(stderr, "%s: not an NGT2 trace\n", path);
        fclose(f);
        return 0;
    }
    t->c_size = hdr[1];
    t->margin = hdr[2];
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 12, SEEK_SET);
    uint32_t *all = (uint32_t *)malloc((size_t)size);
    const size_t words = fread(all, 4, (size_t)(size - 12) / 4, f);
    fclose(f);
    /* first pass: the frames */
    uint32_t frames = 0;
    for (size_t i = 0; i < words;)
    {
        i++; /* the frame's number */
        for (int s = 0; s < SETS; s++)
        {
            if (i + 2 > words)
                goto done;
            i += 2 + all[i] + all[i + 1];
        }
        if (i > words)
            break;
        frames++;
    }
done:
    t->frames = frames;
    t->off = (uint32_t *)malloc(sizeof(uint32_t) * frames * SETS);
    t->na = (uint32_t *)malloc(sizeof(uint32_t) * frames * SETS);
    t->nd = (uint32_t *)malloc(sizeof(uint32_t) * frames * SETS);
    t->d = all;
    size_t i = 0;
    for (uint32_t fr = 0; fr < frames; fr++)
    {
        i++;
        /* written in the order 2, 1, 0 */
        for (int s = SETS - 1; s >= 0; s--)
        {
            const uint32_t k = fr * SETS + (uint32_t)s;
            t->na[k] = all[i];
            t->nd[k] = all[i + 1];
            t->off[k] = (uint32_t)(i + 2);
            i += 2 + all[i] + all[i + 1];
        }
    }
    t->nd_total = words;
    return 1;
}

/* --- The layout: each tile's place on the card ---------------------------------------- */

typedef struct
{
    uint32_t ntiles;   /* the game's tiles (c_size / 128) */
    uint32_t *place;   /* tile -> its tile slot in the layout */
    uint32_t nslots;   /* the layout's tiles (fewer when made unique) */
    uint32_t page;     /* bytes */
    uint32_t npages;
    uint8_t *is_static; /* per page: in flash */
} layout_t;

static inline uint32_t page_of(const layout_t *L, uint32_t tile)
{
    return (uint32_t)(((uint64_t)L->place[tile] * TILE_BYTES) / L->page);
}

/* per tile: in how many frames the training trace used it (drawn or
 * foreseen), and its first frame */
typedef struct
{
    uint32_t *uses, *first;
} usage_t;

static void train(const trace_t *t, uint32_t ntiles, usage_t *u)
{
    u->uses = (uint32_t *)calloc(ntiles, sizeof(uint32_t));
    u->first = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
    for (uint32_t i = 0; i < ntiles; i++)
        u->first[i] = UINT32_MAX;
    /* the union of drawn and foreseen per frame, counted once a frame: kept
     * as a count per tile of the sets it is in */
    uint8_t *in = (uint8_t *)calloc(ntiles, 1);
    uint32_t *live = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
    int32_t *pos = (int32_t *)malloc(sizeof(int32_t) * ntiles);
    for (uint32_t i = 0; i < ntiles; i++)
        pos[i] = -1;
    uint32_t nlive = 0;
    for (uint32_t fr = 0; fr < t->frames; fr++)
    {
        for (int s = S_DRAWN; s <= S_SEEN; s++)
        {
            const uint32_t k = fr * SETS + (uint32_t)s;
            const uint32_t *a = &t->d[t->off[k]], *g = a + t->na[k];
            for (uint32_t j = 0; j < t->na[k]; j++)
                if (a[j] < ntiles && in[a[j]]++ == 0)
                {
                    pos[a[j]] = (int32_t)nlive;
                    live[nlive++] = a[j];
                }
            for (uint32_t j = 0; j < t->nd[k]; j++)
                if (g[j] < ntiles && --in[g[j]] == 0)
                {
                    const uint32_t last = live[--nlive];
                    live[pos[g[j]]] = last;
                    pos[last] = pos[g[j]];
                    pos[g[j]] = -1;
                }
        }
        for (uint32_t j = 0; j < nlive; j++)
        {
            u->uses[live[j]]++;
            if (u->first[live[j]] == UINT32_MAX)
                u->first[live[j]] = fr;
        }
    }
    free(in);
    free(live);
    free(pos);
}

/* the unique tiles: canon[t] the first tile with t's bytes */
static uint32_t *dedup_map(const char *crom, uint32_t ntiles)
{
    FILE *f = fopen(crom, "rb");
    if (!f)
    {
        perror(crom);
        exit(1);
    }
    uint8_t *c = (uint8_t *)malloc((size_t)ntiles * TILE_BYTES);
    if (fread(c, TILE_BYTES, ntiles, f) != ntiles)
    {
        fprintf(stderr, "%s: short\n", crom);
        exit(1);
    }
    fclose(f);
    uint32_t *canon = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
    /* an open hash of the tiles' bytes */
    uint32_t hsize = 1;
    while (hsize < ntiles * 2)
        hsize <<= 1;
    uint32_t *h = (uint32_t *)malloc(sizeof(uint32_t) * hsize);
    memset(h, 0xff, sizeof(uint32_t) * hsize);
    for (uint32_t t = 0; t < ntiles; t++)
    {
        const uint8_t *b = &c[(size_t)t * TILE_BYTES];
        uint64_t x = 1469598103934665603ull;
        for (unsigned i = 0; i < TILE_BYTES; i++)
            x = (x ^ b[i]) * 1099511628211ull;
        uint32_t i = (uint32_t)(x ^ (x >> 32)) & (hsize - 1);
        for (;;)
        {
            if (h[i] == UINT32_MAX)
            {
                h[i] = t;
                canon[t] = t;
                break;
            }
            if (!memcmp(&c[(size_t)h[i] * TILE_BYTES], b, TILE_BYTES))
            {
                canon[t] = h[i];
                break;
            }
            i = (i + 1) & (hsize - 1);
        }
    }
    free(h);
    free(c);
    return canon;
}

enum
{
    L_ORIG,     /* the original order, the flash share its first part */
    L_HOTPAGES, /* the original order, the flash share the pages most used (training) */
    L_HOT,      /* tiles reordered: the most used first (the flash share), the rest by first use */
    L_DEDUP,    /* the unique tiles, in the original order, the flash share their first part */
    L_DEDUPHOT, /* the unique tiles, reordered as L_HOT */
    L_COUNT
};
static const char *layout_name[L_COUNT] = {"orig", "hotpages", "hot", "dedup", "deduphot"};

static const usage_t *sort_u;
static int by_use(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    if (sort_u->uses[x] != sort_u->uses[y])
        return sort_u->uses[x] > sort_u->uses[y] ? -1 : 1;
    if (sort_u->first[x] != sort_u->first[y])
        return sort_u->first[x] < sort_u->first[y] ? -1 : 1;
    return x < y ? -1 : x > y;
}

/* flash_bytes: the static share; hot_share: in L_HOT, the most used tiles
 * fill it, the rest ordered by first use */
static void make_layout(layout_t *L, int kind, uint32_t ntiles, uint32_t page, uint64_t flash_bytes,
                        const usage_t *u, const uint32_t *canon)
{
    L->ntiles = ntiles;
    L->page = page;
    L->place = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
    const int dedup = kind == L_DEDUP || kind == L_DEDUPHOT;
    /* the slots' owners: the tiles (or canonical tiles) in layout order */
    uint32_t *order = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
    uint32_t n = 0;
    for (uint32_t t = 0; t < ntiles; t++)
        if (!dedup || canon[t] == t)
            order[n++] = t;
    usage_t cu = {0, 0};
    if (dedup && u)
    {
        /* a canonical tile's use: its copies' together */
        cu.uses = (uint32_t *)calloc(ntiles, sizeof(uint32_t));
        cu.first = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
        for (uint32_t t = 0; t < ntiles; t++)
            cu.first[t] = UINT32_MAX;
        for (uint32_t t = 0; t < ntiles; t++)
        {
            cu.uses[canon[t]] += u->uses[t];
            if (u->first[t] < cu.first[canon[t]])
                cu.first[canon[t]] = u->first[t];
        }
        u = &cu;
    }
    if (kind == L_HOT || kind == L_DEDUPHOT)
    {
        sort_u = u;
        qsort(order, n, sizeof(uint32_t), by_use);
        /* past the flash share: by first use (then the unused, in order) */
        const uint32_t share = (uint32_t)(flash_bytes / TILE_BYTES);
        if (share < n)
        {
            uint32_t *rest = order + share;
            const uint32_t m = n - share;
            /* sort rest ascending by first use, unused last, ties by number */
            for (uint32_t gap = m / 2; gap > 0; gap /= 2) /* shell sort: fine for this size */
                for (uint32_t i = gap; i < m; i++)
                {
                    const uint32_t v = rest[i];
                    uint32_t j = i;
                    while (j >= gap && (u->first[rest[j - gap]] > u->first[v] ||
                                        (u->first[rest[j - gap]] == u->first[v] && rest[j - gap] > v)))
                    {
                        rest[j] = rest[j - gap];
                        j -= gap;
                    }
                    rest[j] = v;
                }
        }
    }
    uint32_t *slot_of = (uint32_t *)malloc(sizeof(uint32_t) * ntiles);
    for (uint32_t i = 0; i < n; i++)
        slot_of[order[i]] = i;
    for (uint32_t t = 0; t < ntiles; t++)
        L->place[t] = slot_of[dedup ? canon[t] : t];
    L->nslots = n;
    L->npages = (uint32_t)(((uint64_t)n * TILE_BYTES + page - 1) / page);
    L->is_static = (uint8_t *)calloc(L->npages, 1);
    const uint32_t spages = (uint32_t)(flash_bytes / page);
    if (kind == L_HOTPAGES)
    {
        /* the pages most used (the sum of their tiles' uses) */
        uint64_t *pu = (uint64_t *)calloc(L->npages, sizeof(uint64_t));
        for (uint32_t t = 0; t < ntiles; t++)
            pu[page_of(L, t)] += u->uses[t];
        uint32_t *idx = (uint32_t *)malloc(sizeof(uint32_t) * L->npages);
        for (uint32_t p = 0; p < L->npages; p++)
            idx[p] = p;
        /* partial selection: sort indices by use, descending */
        for (uint32_t gap = L->npages / 2; gap > 0; gap /= 2)
            for (uint32_t i = gap; i < L->npages; i++)
            {
                const uint32_t v = idx[i];
                uint32_t j = i;
                while (j >= gap && pu[idx[j - gap]] < pu[v])
                {
                    idx[j] = idx[j - gap];
                    j -= gap;
                }
                idx[j] = v;
            }
        for (uint32_t i = 0; i < spages && i < L->npages; i++)
            L->is_static[idx[i]] = 1;
        free(pu);
        free(idx);
    }
    else
        for (uint32_t p = 0; p < spages && p < L->npages; p++)
            L->is_static[p] = 1;
    free(order);
    free(slot_of);
    if (cu.uses)
    {
        free(cu.uses);
        free(cu.first);
    }
}

/* --- The card ----------------------------------------------------------------------- */

typedef struct
{
    const char *name;
    double bytes_per_ms; /* sustained, into PSRAM */
    double access_ms;    /* per run of consecutive pages (command, the card's latency) */
    double bg_share;     /* of a frame's time, the card's for the background in play */
} card_t;
static const card_t cards[] = {
    {"spi", 2.0 * 1024 * 1024 / 1000, 0.5, 0.6},
    {"sdio12", 12.0 * 1024 * 1024 / 1000, 0.25, 0.6},
    {"sdio20", 20.0 * 1024 * 1024 / 1000, 0.2, 0.6},
};
#define NCARDS (int)(sizeof(cards) / sizeof(cards[0]))

/* --- The simulation ------------------------------------------------------------------ */

typedef struct
{
    uint32_t frames;
    double wall_ms, hold_ms, hold_max_ms;
    uint32_t holds, holds_scene, holds_other;
    double startup_hold_ms;
    uint32_t popin_frames, popin_pages;
    uint64_t bytes_read;
    uint32_t overflow;  /* frames whose pages did not fit the cache */
    uint32_t stalls, stalls_other, frames_lost; /* holds longer than the slack */
    uint32_t pages_used, pages_used_static; /* the pages the trace used */
    uint32_t hold_hist[8]; /* <=17 ms, <=50, <=100, <=250, <=500, <=1000, <=2000, more */
} result_t;

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

typedef struct
{
    /* per page */
    uint8_t *cached;
    uint32_t *last;          /* the frame it was last used in */
    int32_t *prev, *next;    /* the cache's recency list (head: most recent) */
    uint16_t *cnt[SETS];     /* the set's tiles on the page */
    int32_t *pos[SETS];
    uint32_t *list[SETS];    /* the pages in the set */
    uint32_t nlist[SETS];
    int32_t head, tail;
    uint32_t ncached, cap;
} cache_t;

static void lru_unlink(cache_t *c, uint32_t p)
{
    if (c->prev[p] >= 0)
        c->next[c->prev[p]] = c->next[p];
    else
        c->head = c->next[p];
    if (c->next[p] >= 0)
        c->prev[c->next[p]] = c->prev[p];
    else
        c->tail = c->prev[p];
    c->prev[p] = c->next[p] = -1;
}

static void lru_front(cache_t *c, uint32_t p)
{
    c->prev[p] = -1;
    c->next[p] = c->head;
    if (c->head >= 0)
        c->prev[c->head] = (int32_t)p;
    c->head = (int32_t)p;
    if (c->tail < 0)
        c->tail = (int32_t)p;
}

static void touch(cache_t *c, uint32_t p, uint32_t fr)
{
    c->last[p] = fr;
    if (c->cached[p])
    {
        lru_unlink(c, p);
        lru_front(c, p);
    }
}

/* p in, at the front; the least recent out while over capacity, never one
 * of this frame's (overflow then) */
static int insert(cache_t *c, uint32_t p, uint32_t fr)
{
    int over = 0;
    c->cached[p] = 1;
    c->last[p] = fr;
    lru_front(c, p);
    c->ncached++;
    while (c->ncached > c->cap)
    {
        const int32_t v = c->tail;
        if (v < 0 || c->last[v] == fr)
        {
            over = 1;
            break;
        }
        lru_unlink(c, (uint32_t)v);
        c->cached[v] = 0;
        c->ncached--;
    }
    return over;
}

static void set_add(cache_t *c, int s, uint32_t p, uint32_t *newpages)
{
    if (c->cnt[s][p]++ == 0)
    {
        c->pos[s][p] = (int32_t)c->nlist[s];
        c->list[s][c->nlist[s]++] = p;
        if (newpages)
            (*newpages)++;
    }
}

static void set_del(cache_t *c, int s, uint32_t p)
{
    if (--c->cnt[s][p] == 0)
    {
        const uint32_t last = c->list[s][--c->nlist[s]];
        c->list[s][c->pos[s][p]] = last;
        c->pos[s][last] = c->pos[s][p];
        c->pos[s][p] = -1;
    }
}

/* time to read pages (sorted), consecutive ones as one run */
static double read_ms(const card_t *k, const uint32_t *pages, uint32_t n, uint32_t page)
{
    double ms = 0;
    for (uint32_t i = 0; i < n;)
    {
        uint32_t j = i + 1;
        while (j < n && pages[j] == pages[j - 1] + 1)
            j++;
        ms += k->access_ms + (double)(j - i) * page / k->bytes_per_ms;
        i = j;
    }
    return ms;
}

static double fill_mb_s = 16.0, slack_ms = 6.0;

static void simulate(const trace_t *t, const layout_t *L, uint64_t cache_bytes, const card_t *k0, int margin,
                     result_t *r)
{
    card_t kk0 = *k0;
    const double fill = fill_mb_s * 1024 * 1024 / 1000;
    if (kk0.bytes_per_ms > fill)
        kk0.bytes_per_ms = fill;
    const card_t *k = &kk0;
    memset(r, 0, sizeof(*r));
    const uint32_t np = L->npages;
    cache_t c;
    memset(&c, 0, sizeof(c));
    c.cached = (uint8_t *)calloc(np, 1);
    c.last = (uint32_t *)malloc(sizeof(uint32_t) * np);
    c.prev = (int32_t *)malloc(sizeof(int32_t) * np);
    c.next = (int32_t *)malloc(sizeof(int32_t) * np);
    for (uint32_t p = 0; p < np; p++)
    {
        c.last[p] = UINT32_MAX;
        c.prev[p] = c.next[p] = -1;
    }
    for (int s = 0; s < SETS; s++)
    {
        c.cnt[s] = (uint16_t *)calloc(np, sizeof(uint16_t));
        c.pos[s] = (int32_t *)malloc(sizeof(int32_t) * np);
        c.list[s] = (uint32_t *)malloc(sizeof(uint32_t) * np);
    }
    c.head = c.tail = -1;
    c.cap = (uint32_t)(cache_bytes / L->page);
    uint32_t *miss = (uint32_t *)malloc(sizeof(uint32_t) * np);
    uint32_t *queue = (uint32_t *)malloc(sizeof(uint32_t) * np);
    uint8_t *queued = (uint8_t *)calloc(np, 1);
    uint8_t *used = (uint8_t *)calloc(np, 1);
    uint32_t nq = 0;
    const uint32_t ntiles = L->ntiles;
    for (uint32_t fr = 0; fr < t->frames; fr++)
    {
        uint32_t newseen = 0;
        for (int s = SETS - 1; s >= 0; s--)
        {
            const uint32_t kk = fr * SETS + (uint32_t)s;
            const uint32_t *a = &t->d[t->off[kk]], *g = a + t->na[kk];
            for (uint32_t j = 0; j < t->na[kk]; j++)
                if (a[j] < ntiles)
                    set_add(&c, s, page_of(L, a[j]), s == S_SEEN ? &newseen : NULL);
            for (uint32_t j = 0; j < t->nd[kk]; j++)
                if (g[j] < ntiles)
                    set_del(&c, s, page_of(L, g[j]));
        }
        for (uint32_t j = 0; j < c.nlist[S_DRAWN]; j++)
            if (!used[c.list[S_DRAWN][j]])
            {
                used[c.list[S_DRAWN][j]] = 1;
                r->pages_used++;
                r->pages_used_static += L->is_static[c.list[S_DRAWN][j]];
            }
        /* the look at the picture's first line: the foreseen pages, pinned */
        uint32_t nm = 0;
        for (uint32_t j = 0; j < c.nlist[S_SEEN]; j++)
        {
            const uint32_t p = c.list[S_SEEN][j];
            if (L->is_static[p])
                continue;
            touch(&c, p, fr);
            if (!c.cached[p])
                miss[nm++] = p;
        }
        double hold = 0;
        if (nm)
        {
            qsort(miss, nm, sizeof(uint32_t), cmp_u32);
            hold = read_ms(k, miss, nm, L->page);
            for (uint32_t j = 0; j < nm; j++)
            {
                r->overflow += (uint32_t)insert(&c, miss[j], fr);
                queued[miss[j]] = 0;
            }
            r->bytes_read += (uint64_t)nm * L->page;
            if (fr < STARTUP_FRAMES)
                r->startup_hold_ms += hold;
            else
            {
                const int scene = newseen >= 8 && newseen * 2 > c.nlist[S_SEEN];
                r->holds++;
                if (scene)
                    r->holds_scene++;
                else
                    r->holds_other++;
                r->hold_ms += hold;
                if (hold > r->hold_max_ms)
                    r->hold_max_ms = hold;
                if (hold > slack_ms)
                {
                    r->stalls++;
                    if (!scene)
                        r->stalls_other++;
                    r->frames_lost += (uint32_t)((hold - slack_ms) / FRAME_MS) + 1;
                }
                const double lim[7] = {17, 50, 100, 250, 500, 1000, 2000};
                int b = 0;
                while (b < 7 && hold > lim[b])
                    b++;
                r->hold_hist[b]++;
            }
        }
        /* the frame drawn: pages not foreseen and not in pop in */
        uint32_t pop = 0;
        for (uint32_t j = 0; j < c.nlist[S_DRAWN]; j++)
        {
            const uint32_t p = c.list[S_DRAWN][j];
            if (L->is_static[p])
                continue;
            touch(&c, p, fr);
            if (!c.cached[p])
            {
                pop++;
                if (!queued[p])
                {
                    /* the queue (last in, first read) */
                    queued[p] = 1;
                    queue[nq++] = p;
                }
            }
        }
        if (pop && fr >= STARTUP_FRAMES)
        {
            r->popin_frames++;
            r->popin_pages += pop;
        }
        /* the background: the queue (pop-ins), then the margin's pages */
        double budget = FRAME_MS * k->bg_share;
        int32_t lastp = -2;
        while (nq && budget > 0)
        {
            const uint32_t p = queue[--nq];
            queued[p] = 0;
            if (c.cached[p] || L->is_static[p])
                continue;
            budget -= (lastp + 1 == (int32_t)p ? 0 : k->access_ms) + L->page / k->bytes_per_ms;
            r->overflow += (uint32_t)insert(&c, p, fr);
            r->bytes_read += L->page;
            lastp = (int32_t)p;
        }
        if (margin)
            for (uint32_t j = 0; j < c.nlist[S_MARGIN] && budget > 0; j++)
            {
                const uint32_t p = c.list[S_MARGIN][j];
                if (c.cached[p] || L->is_static[p])
                    continue;
                if (c.ncached >= c.cap && c.tail >= 0 && c.last[c.tail] + 1 >= fr)
                    break; /* nothing old enough to make room for a guess */
                budget -= (lastp + 1 == (int32_t)p ? 0 : k->access_ms) + L->page / k->bytes_per_ms;
                r->overflow += (uint32_t)insert(&c, p, fr);
                r->bytes_read += L->page;
                lastp = (int32_t)p;
            }
        r->wall_ms += FRAME_MS + hold;
    }
    r->frames = t->frames;
    free(c.cached);
    free(c.last);
    free(c.prev);
    free(c.next);
    for (int s = 0; s < SETS; s++)
    {
        free(c.cnt[s]);
        free(c.pos[s]);
        free(c.list[s]);
    }
    free(miss);
    free(queue);
    free(queued);
    free(used);
}

static void print_result(const char *what, const result_t *r, int csv)
{
    const double minutes = (r->wall_ms - (double)STARTUP_FRAMES * FRAME_MS) / 60000.0;
    const double frac = r->hold_ms / (r->wall_ms > 0 ? r->wall_ms : 1) * 100;
    if (csv)
    {
        printf("%s,%.3f,%.0f,%u,%.2f,%.2f,%.0f,%.2f,%.1f,%u,%u,%.2f,%.3f,%u,%u", what, frac, r->hold_max_ms, r->holds,
               r->holds_other / minutes, r->holds_scene / minutes, r->startup_hold_ms, r->popin_frames / minutes,
               (double)r->bytes_read / (1024.0 * 1024) / (r->wall_ms / 60000.0), r->overflow, r->stalls,
               r->stalls_other / minutes, r->frames_lost * 100.0 / r->frames, r->pages_used, r->pages_used_static);
        for (int b = 0; b < 8; b++)
            printf(",%u", r->hold_hist[b]);
        printf("\n");
        return;
    }
    printf("%s\n", what);
    printf("  held %.2f%% of the time, %u holds (%.2f a minute outside scene changes, %.2f at them), longest %.0f ms\n",
           frac, r->holds, r->holds_other / minutes, r->holds_scene / minutes, r->hold_max_ms);
    printf("  stalls (holds over %.0f ms): %u, %.2f a minute outside scene changes, %u frames shown twice (%.3f%%)\n",
           slack_ms, r->stalls, r->stalls_other / minutes, r->frames_lost, r->frames_lost * 100.0 / r->frames);
    printf("  pages used: %u, %u of them in flash\n", r->pages_used, r->pages_used_static);
    printf("  holds by length: <=17 ms %u, <=50 %u, <=100 %u, <=250 %u, <=500 %u, <=1 s %u, <=2 s %u, more %u\n",
           r->hold_hist[0], r->hold_hist[1], r->hold_hist[2], r->hold_hist[3], r->hold_hist[4], r->hold_hist[5],
           r->hold_hist[6], r->hold_hist[7]);
    printf("  start (first 10 s): %.0f ms held; pop-in in %.2f frames a minute (%u pages); card %.1f MB a minute%s\n",
           r->startup_hold_ms, r->popin_frames / minutes, r->popin_pages,
           (double)r->bytes_read / (1024.0 * 1024) / (r->wall_ms / 60000.0), r->overflow ? " (cache overflowed)" : "");
}

int main(int argc, char **argv)
{
    const char *test_path = NULL, *train_path = NULL, *crom = NULL;
    uint64_t flash_kb = 12 * 1024, cache_kb = 6656;
    uint32_t page_kb = 4;
    int card = 0, layout = L_ORIG, margin = 1, csv = 0, sweep = 0;
    for (int i = 1; i < argc; i++)
    {
        const char *a = argv[i];
        const int more = i + 1 < argc;
        if (!strcmp(a, "--train") && more)
            train_path = argv[++i];
        else if (!strcmp(a, "--crom") && more)
            crom = argv[++i];
        else if (!strcmp(a, "--flash") && more)
            flash_kb = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(a, "--cache") && more)
            cache_kb = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(a, "--page") && more)
            page_kb = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(a, "--card") && more)
        {
            const char *n = argv[++i];
            card = -1;
            for (int k = 0; k < NCARDS; k++)
                if (!strcmp(n, cards[k].name))
                    card = k;
            if (card < 0)
            {
                fprintf(stderr, "card: spi, sdio12 or sdio20\n");
                return 2;
            }
        }
        else if (!strcmp(a, "--layout") && more)
        {
            const char *n = argv[++i];
            layout = -1;
            for (int k = 0; k < L_COUNT; k++)
                if (!strcmp(n, layout_name[k]))
                    layout = k;
            if (layout < 0)
            {
                fprintf(stderr, "layout: orig, hotpages, hot, dedup or deduphot\n");
                return 2;
            }
        }
        else if (!strcmp(a, "--fill") && more)
            fill_mb_s = atof(argv[++i]);
        else if (!strcmp(a, "--slack") && more)
            slack_ms = atof(argv[++i]);
        else if (!strcmp(a, "--no-margin"))
            margin = 0;
        else if (!strcmp(a, "--csv"))
            csv = 1;
        else if (!strcmp(a, "--sweep"))
            sweep = 1;
        else if (a[0] != '-' && !test_path)
            test_path = a;
        else
        {
            fprintf(stderr, "usage: pagesim TEST.ngt [--train T.ngt] [--crom FILE] [--flash KB] [--cache KB] [--page KB]\n"
                            "               [--card spi|sdio12|sdio20] [--layout orig|hotpages|hot|dedup|deduphot]\n"
                            "               [--no-margin] [--csv] [--sweep]\n");
            return 2;
        }
    }
    if (!test_path)
        return 2;
    trace_t test, tr;
    if (!load_trace(test_path, &test))
        return 1;
    const uint32_t ntiles = test.c_size / TILE_BYTES;
    usage_t u = {0, 0};
    if (train_path)
    {
        if (!load_trace(train_path, &tr))
            return 1;
        train(&tr, ntiles, &u);
    }
    uint32_t *canon = crom ? dedup_map(crom, ntiles) : NULL;
    if (!csv)
        fprintf(stderr, "%s: %u frames, graphics %u KB (%u tiles)%s\n", test_path, test.frames, test.c_size >> 10,
                ntiles, canon ? "" : "");
    if (sweep)
    {
        static const uint32_t pages[] = {2, 4, 8, 16, 32};
        static const uint64_t caches[] = {3 * 1024, 4608, 6656};
        printf("layout,page_kb,cache_kb,card,flash_kb,margin,held_pct,longest_ms,holds,other_per_min,scene_per_min,"
               "startup_ms,popin_per_min,card_mb_per_min,overflow,stalls,stalls_other_per_min,lost_pct,pages_used,"
               "pages_used_static,h17,h50,h100,h250,h500,h1000,h2000,hmore\n");
        for (int l = 0; l < L_COUNT; l++)
        {
            if ((l == L_DEDUP || l == L_DEDUPHOT) && !canon)
                continue;
            if ((l == L_HOTPAGES || l == L_HOT || l == L_DEDUPHOT) && !train_path)
                continue;
            for (unsigned pi = 0; pi < sizeof(pages) / sizeof(pages[0]); pi++)
            {
                layout_t L;
                make_layout(&L, l, ntiles, pages[pi] * 1024, flash_kb * 1024, train_path ? &u : NULL, canon);
                for (unsigned ci = 0; ci < sizeof(caches) / sizeof(caches[0]); ci++)
                    for (int k = 0; k < NCARDS; k++)
                    {
                        result_t r;
                        simulate(&test, &L, caches[ci] * 1024, &cards[k], margin, &r);
                        char what[160];
                        snprintf(what, sizeof(what), "%s,%u,%llu,%s,%llu,%d", layout_name[l], pages[pi],
                                 (unsigned long long)caches[ci], cards[k].name, (unsigned long long)flash_kb, margin);
                        print_result(what, &r, 1);
                    }
                free(L.place);
                free(L.is_static);
            }
        }
        return 0;
    }
    if ((layout == L_HOTPAGES || layout == L_HOT || layout == L_DEDUPHOT) && !train_path)
    {
        fprintf(stderr, "layout %s needs --train\n", layout_name[layout]);
        return 2;
    }
    if ((layout == L_DEDUP || layout == L_DEDUPHOT) && !canon)
    {
        fprintf(stderr, "layout %s needs --crom\n", layout_name[layout]);
        return 2;
    }
    layout_t L;
    make_layout(&L, layout, ntiles, page_kb * 1024, flash_kb * 1024, train_path ? &u : NULL, canon);
    if (!csv)
    {
        uint32_t ns = 0;
        for (uint32_t p = 0; p < L.npages; p++)
            ns += L.is_static[p];
        fprintf(stderr, "layout %s: %u tiles in %u pages of %u KB, %u in flash (%u KB), cache %llu KB, card %s%s\n",
                layout_name[layout], L.nslots, L.npages, page_kb, ns, ns * page_kb, (unsigned long long)cache_kb,
                cards[card].name, margin ? ", margin read ahead" : "");
    }
    result_t r;
    simulate(&test, &L, cache_kb * 1024, &cards[card], margin, &r);
    print_result(test_path, &r, csv);
    return 0;
}
