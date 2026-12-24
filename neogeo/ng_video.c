/*
 * The LSPC: the video RAM and its port, the palette, the sprites and the fix
 * layer, drawn a line at a time.
 *
 * As MAME's neosprite_base_device: at the start of line L the LSPC draws
 * line L - 1 (with the video RAM as it is then) and lists the sprites on
 * line L (up to 96, in the video RAM at 0x8600 or 0x8680 by the line's
 * parity). Here the line starts are passed lazily: ng_video_sync() does those
 * up to the 68000's time now, and the 68000's writes that change the
 * picture call it first. So the picture is MAME's to the line, raster
 * effects included.
 *
 * The drawing (draw_sprites, the fix layer, the palette's resistor weights)
 * is MAME's (neogeo_spr.cpp, neogeo_v.cpp); the L0 table (the vertical
 * shrink) is generated as ares does (ng_l0.h).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "ng_cpager.h"
#include "ng_internal.h"
#include "ng_l0.h"

#define MAX_SPRITES 381
#define MAX_PER_LINE 96

static const uint16_t zoom_x_tables[16] = {0x0080, 0x0880, 0x0888, 0x2888, 0x288a, 0x2a8a, 0x2aaa, 0xaaaa,
                                           0xaaea, 0xbaea, 0xbaeb, 0xbbeb, 0xbbef, 0xfbef, 0xfbff, 0xffff};
/* the source pixels a row shrunk to zoom_x + 1 pixels shows, left to right
 * (the bits of zoom_x_tables[zoom_x], from the top) */
static uint8_t NG_RAM_DATA zoom_src[16][16] = {
    {8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {4, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {4, 8, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 4, 8, 12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 4, 8, 12, 14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 4, 6, 8, 12, 14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {2, 4, 6, 8, 10, 12, 14, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 2, 4, 6, 8, 10, 12, 14, 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 2, 4, 6, 8, 9, 10, 12, 14, 0, 0, 0, 0, 0, 0, 0},
    {0, 2, 3, 4, 6, 8, 9, 10, 12, 14, 0, 0, 0, 0, 0, 0},
    {0, 2, 3, 4, 6, 8, 9, 10, 12, 14, 15, 0, 0, 0, 0, 0},
    {0, 2, 3, 4, 6, 7, 8, 9, 10, 12, 14, 15, 0, 0, 0, 0},
    {0, 2, 3, 4, 6, 7, 8, 9, 10, 12, 13, 14, 15, 0, 0, 0},
    {0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 12, 13, 14, 15, 0, 0},
    {0, 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 0},
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}};

/* a 5-bit colour level, normal or dark, normal or shadowed (MAME's
 * m_palette_lookup), as 8 bits */
static uint8_t level8[32][4];

/* --- The palette's levels (MAME's compute_resistor_weights) ------------------- */

static double weights(const double *r, double pulldown, double *w, double scaler)
{
    double v[5];
    for (int n = 0; n < 5; n++)
    {
        double r0 = pulldown == 0 ? 1.0 / 1e12 : 1.0 / pulldown;
        double r1 = 1.0 / 1e12;
        for (int j = 0; j < 5; j++)
        {
            if (j == n)
                r1 += 1.0 / r[j];
            else
                r0 += 1.0 / r[j];
        }
        r0 = 1.0 / r0;
        r1 = 1.0 / r1;
        double vout = 255.0 * r0 / (r1 + r0);
        v[n] = vout < 0 ? 0 : vout > 255 ? 255 : vout;
    }
    if (scaler < 0)
    {
        double sum = 0;
        for (int n = 0; n < 5; n++)
            sum += v[n];
        scaler = 255.0 / sum;
    }
    for (int n = 0; n < 5; n++)
        w[n] = scaler * v[n];
    return scaler;
}

static void make_levels(void)
{
    static const double r[5] = {3900, 2200, 1000, 470, 220};
    double wn[5], wd[5], ws[5], wds[5];
    const double scaler = weights(r, 0, wn, -1);
    weights(r, 8200, wd, scaler);
    weights(r, 150, ws, scaler);
    weights(r, 1.0 / ((1.0 / 8200) + (1.0 / 150)), wds, scaler);
    const double *set[4] = {wn, wd, ws, wds};
    for (int i = 0; i < 32; i++)
        for (int k = 0; k < 4; k++)
        {
            double sum = 0;
            for (int b = 0; b < 5; b++)
                if (i & (1 << b))
                    sum += set[k][b];
            level8[i][k] = (uint8_t)(int)(sum + 0.5);
        }
}

static uint16_t NG_HOT(colour)(uint16_t d, int shadow)
{
    const int dark = d >> 15;
    const int r = ((d >> 14) & 1) | ((d >> 7) & 0x1e);
    const int g = ((d >> 13) & 1) | ((d >> 3) & 0x1e);
    const int b = ((d >> 12) & 1) | ((d << 1) & 0x1e);
    const int k = dark + (shadow ? 2 : 0);
    return (uint16_t)(((level8[r][k] >> 3) << 10) | ((level8[g][k] >> 3) << 5) | (level8[b][k] >> 3));
}

void NG_HOT(ng_palette_w)(unsigned offset, uint16_t v, uint16_t mask)
{
    ng_video_sync();
    const uint16_t d = (uint16_t)((ng.pal[offset] & ~mask) | (v & mask));
    ng.pal[offset] = d;
    if ((offset & 0x1000) == ((ng.latch & NG_LATCH_PALBANK) ? 0x1000u : 0u))
        ng.pens[offset & 0xfff] = colour(d, ng.latch & NG_LATCH_SHADOW);
    const int k = ng_video_next_k();
    if (k > 40 && k <= 264)
        ng.stats.pal_writes_mid++;
}

/* The bank shown or the shadow changed (rare: a few times a minute): the
 * pens again. */
void ng_palette_refresh(void)
{
    const uint16_t *pal = &ng.pal[(ng.latch & NG_LATCH_PALBANK) ? 0x1000 : 0];
    const int shadow = ng.latch & NG_LATCH_SHADOW;
    for (int i = 0; i < 0x1000; i++)
        ng.pens[i] = colour(pal[i], shadow);
}

/* --- The video RAM's port ------------------------------------------------------ */

/* The word at address a (< 0x8800), and the words stored with it from there */
static inline uint16_t *vram_at(unsigned a, unsigned *run)
{
    if (a < NG_VR_SCB1_END)
    {
        *run = NG_VR_SCB1_END - a;
        return &ng.vram[a];
    }
    if (a < NG_VR_FIX)
    {
        *run = NG_VR_FIX - a;
        return &ng.vram_cold[a - NG_VR_SCB1_END];
    }
    if (a < NG_VR_FIX_END)
    {
        *run = NG_VR_FIX_END - a;
        return &ng.vram[NG_VR_FIX_AT(a)];
    }
    if (a < NG_VR_HI)
    {
        *run = NG_VR_HI - a;
        return &ng.vram_cold[(NG_VR_FIX - NG_VR_SCB1_END) + (a - NG_VR_FIX_END)];
    }
    if (a < NG_VR_HI_END)
    {
        *run = NG_VR_HI_END - a;
        return &ng.vram[NG_VR_HI_AT(a)];
    }
    *run = 0x8800u - a;
    return &ng.vram_cold[(NG_VR_FIX - NG_VR_SCB1_END) + (NG_VR_HI - NG_VR_FIX_END) + (a - NG_VR_HI_END)];
}

static inline uint16_t *vram_word(unsigned a)
{
    unsigned run;
    return vram_at(a, &run);
}

const uint16_t *ng_vram_run(unsigned addr, unsigned *n)
{
    return vram_at(addr, n);
}

void ng_set_vram_cold(uint16_t *words)
{
    ng.vram_cold = words;
}

void ng_set_palette_ram(uint16_t *words)
{
    ng.pal = words;
}

void ng_vram_clear(void)
{
    ng.sprites_moved = 1;
    memset(ng.vram, 0, sizeof(ng.vram));
    memset(ng.vram_cold, 0, NG_VRAM_COLD * sizeof(uint16_t));
}

static inline int vram_cold(unsigned a)
{
    return (a >= NG_VR_SCB1_END && a < NG_VR_FIX) || (a >= NG_VR_FIX_END && a < NG_VR_HI) || a >= NG_VR_HI_END;
}

/* The read buffer (REG_VRAMRW) holds the word at the address as it was set
 * (MAME's m_videoram_read_buffer). In the line lists (0x8600-0x86ff, which
 * the stage L writes) it is taken at once, the rows handed over done; any
 * other word only the 68000's writes change, and each of those moves the
 * address on and takes the buffer anew: so it is the same taken when it is
 * read (ng_vram_read_buffer()), which the games hardly do. */
static void NG_HOT(vram_latch)(void)
{
    if ((ng.vram_addr & 0xff00) == 0x8600)
    {
        ng_video_sync();
        ng.vram_buf = *vram_word(ng.vram_addr);
        ng.vram_latched = 1;
    }
    else
        ng.vram_latched = 0;
}

uint16_t ng_vram_read_buffer(void)
{
    ng.stats.vram_reads++;
    if (!ng.vram_latched)
    {
        ng_video_sync(); /* the writes logged applied (vlog) */
        ng.vram_buf = *vram_word(ng.vram_addr);
        ng.vram_latched = 1;
    }
    return ng.vram_buf;
}

void NG_HOT(ng_vram_addr_w)(uint16_t v)
{
    ng.vram_addr = (v & 0x8000) ? (v & 0x87ff) : v;
    if (vram_cold(ng.vram_addr))
        ng.stats.vram_cold++;
    vram_latch();
}

static inline void NG_HOT(vram_put)(uint16_t a, uint16_t v)
{
    *vram_word(a) = v;
    if ((a & 0xfe00) == 0x8200)
        ng.sprites_moved = 1; /* SCB3: the line lists afresh (parse_sprites) */
}

static bool NG_HOT(vlog_write)(uint16_t a, uint16_t v);
static bool NG_HOT(vlog_pending)(uint16_t a);

/* A write of the value the word holds already changes nothing, so it is
 * neither logged nor waited for: where no write to the word is logged still
 * (vlog_pending()), the 68000's view of it is the video RAM's. Games write
 * their sprite tables whole each frame: during the picture 92% of Metal
 * Slug 2's sprite writes store the value there already (Metal Slug, KOF '98
 * and Blazing Star 81-90%), and each would wait for the drawing with the log
 * full. */
void NG_HOT(ng_vram_data_w)(uint16_t v)
{
    const uint16_t a = ng.vram_addr;
    const int k = ng_video_next_k();
    if (k > 40 && k <= 264)
        ng.stats.vram_writes_mid++;
    if (!vlog_pending(a) && *vram_word(a) == v)
        ng.stats.vram_same++;
    else if (!vlog_write(a, v))
    {
        ng_video_sync();
        vram_put(a, v);
    }
    const uint16_t next = (uint16_t)((a & 0x8000) | ((a + ng.vram_mod) & 0x7fff));
    ng.vram_addr = (next & 0x8000) ? (next & 0x87ff) : next;
    if (vram_cold(ng.vram_addr))
        ng.stats.vram_cold++;
    vram_latch();
}

void NG_HOT(ng_vram_mod_w)(uint16_t v)
{
    ng.vram_mod = v;
}

void ng_anim_tick(void)
{
    if (ng.anim_frame_counter == 0)
    {
        ng.anim_frame_counter = ng.anim_speed;
        ng.anim_counter++;
    }
    else
        ng.anim_frame_counter--;
}

/* --- Tracing (the paging study; NG_TRACE, the host's build) ---------------------- */

#ifdef NG_TRACE
typedef struct
{
    uint8_t *seen; /* a bit per tile */
    uint32_t *list;
    int n, cap;
} tset_t;
static tset_t tsets[NG_TRACE_SETS];
static int trace_on, trace_into; /* the set walk_next()'s tiles go to */

void ng_trace_tiles(int on)
{
    if (!on || trace_on)
        return;
    const uint32_t tiles = (ng.c_mask + 1) >> 8;
    for (int s = 0; s < NG_TRACE_SETS; s++)
    {
        tsets[s].seen = (uint8_t *)calloc(tiles / 8 + 1, 1);
        tsets[s].cap = 1 << 16;
        tsets[s].list = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)tsets[s].cap);
    }
    trace_on = 1;
}

static void trace_tile(uint32_t tile)
{
    tset_t *t = &tsets[trace_into];
    if (t->seen[tile >> 3] & (1u << (tile & 7)))
        return;
    t->seen[tile >> 3] |= (uint8_t)(1u << (tile & 7));
    if (t->n == t->cap)
    {
        t->cap *= 2;
        t->list = (uint32_t *)realloc(t->list, sizeof(uint32_t) * (size_t)t->cap);
    }
    t->list[t->n++] = tile;
}

const uint32_t *ng_frame_tiles(int set, int *n)
{
    if (!trace_on || set < 0 || set >= NG_TRACE_SETS)
    {
        *n = 0;
        return NULL;
    }
    tset_t *t = &tsets[set];
    for (int i = 0; i < t->n; i++)
        t->seen[t->list[i] >> 3] = 0;
    *n = t->n;
    t->n = 0;
    return t->list;
}
#else
void ng_trace_tiles(int on)
{
    (void)on;
}

const uint32_t *ng_frame_tiles(int set, int *n)
{
    (void)set;
    *n = 0;
    return NULL;
}
#endif

/* --- The sprites --------------------------------------------------------------------- */

static inline int on_line(int line, int y, int rows)
{
    return rows == 0 || rows >= 0x20 || ((line - y) & 0x1ff) < rows * 0x10;
}

/* The line's list: the first 96 sprites, by number, whose block (its first
 * sprite's Y and height, SCB3) covers the line, as MAME's parse_sprites().
 *
 * Instead of testing the 381 sprites on each line, the sprites on the line
 * are kept as a bitmap from line to line: a sprite enters it on the line its
 * block starts and leaves it on the line after its block ends (the events,
 * found once from SCB3). The bitmap is made afresh by testing every sprite
 * on the first line shown, on a line that does not follow the last one
 * listed, and after SCB3 was written (sprites_moved). */
#define LIST_LINES NG_H /* the lines listed: NG_PIC_TOP.. */
static uint32_t NG_RAM_DATA active[(MAX_SPRITES + 31) / 32];
static uint16_t NG_RAM_DATA ev_head[2][LIST_LINES]; /* per line: the first sprite to enter / leave, or NO_SPR */
static uint16_t NG_RAM_DATA ev_next[2][MAX_SPRITES];
static int listed_line = -1; /* the last line listed */
#define NO_SPR 0xffffu

/* the events for the lines after `line`, and the bitmap at `line` */
static void NG_HOT(list_restart)(int line)
{
    ng.stats.list_restarts++;
    for (int e = 0; e < 2; e++)
        for (int i = 0; i < LIST_LINES; i++)
            ev_head[e][i] = NO_SPR;
    for (int w = 0; w < (MAX_SPRITES + 31) / 32; w++)
        active[w] = 0;
    int y = 0, rows = 0;
    for (int n = 0; n < MAX_SPRITES; n++)
    {
        const uint16_t yc = ng.vram[NG_VR_HI_AT(0x8200 | n)];
        if (!(yc & 0x40))
        {
            y = 0x200 - (yc >> 7);
            rows = yc & 0x3f;
        }
        if (rows == 0)
            continue;
        if (on_line(line, y, rows))
            active[n >> 5] |= 1u << (n & 31);
        if (rows >= 0x20)
            continue; /* every line */
        /* enters on line y, leaves on line y + height (both mod 512) */
        const int at[2] = {y & 0x1ff, (y + rows * 0x10) & 0x1ff};
        for (int e = 0; e < 2; e++)
        {
            const int i = at[e] - NG_PIC_TOP;
            if (at[e] > line && i < LIST_LINES)
            {
                ev_next[e][n] = ev_head[e][i];
                ev_head[e][i] = (uint16_t)n;
            }
        }
    }
    ng.sprites_moved = 0;
}

/* The line lists in flight, for the rows drawn in parallel (see
 * ng_video_work()): line v's in slot v % RING, with its count, from its
 * line start until its row is drawn. */
#define RING 4
static uint16_t ring_list[RING][MAX_PER_LINE + 1];
static int ring_n[RING];
static volatile uint8_t ring_busy[RING];

static void NG_HOT(parse_sprites)(int line)
{
    if (line != listed_line + 1 || line == NG_PIC_TOP || ng.sprites_moved)
        list_restart(line);
    else
    {
        const int i = line - NG_PIC_TOP;
        for (unsigned n = ev_head[1][i]; n != NO_SPR; n = ev_next[1][n])
            active[n >> 5] &= ~(1u << (n & 31));
        for (unsigned n = ev_head[0][i]; n != NO_SPR; n = ev_next[0][n])
            active[n >> 5] |= 1u << (n & 31);
    }
    listed_line = line;
    uint16_t *list = &ng.vram[NG_VR_HI_AT((line & 1) ? 0x8680 : 0x8600)];
    int count = 0;
    for (int w = 0; w < (MAX_SPRITES + 31) / 32 && count < MAX_PER_LINE; w++)
    {
        for (uint32_t bits = active[w]; bits && count < MAX_PER_LINE; bits &= bits - 1)
        {
            *list++ = (uint16_t)((w << 5) | __builtin_ctz(bits));
            count++;
        }
    }
    if ((uint32_t)count > ng.stats.sprites_line_max)
        ng.stats.sprites_line_max = (uint32_t)count;
    ng.stats.line_hist[count]++;
    ng.stats.listed += (uint32_t)count;
    for (int i = 0; i < MAX_PER_LINE - count + 1; i++)
        list[i] = 0;
    /* and the copy the row is drawn from */
    const int slot = line & (RING - 1);
    const uint16_t *src = &ng.vram[NG_VR_HI_AT((line & 1) ? 0x8680 : 0x8600)];
    for (int i = 0; i < count; i++)
        ring_list[slot][i] = src[i];
    ring_list[slot][count] = 0;
    ring_n[slot] = count;
}

/* --- The sprites' graphics, packed ---------------------------------------------- */

/* bit i of v to bit 4i */
static inline uint32_t spread8(uint32_t v)
{
    v = (v | v << 12) & 0x000f000fu;
    v = (v | v << 6) & 0x03030303u;
    return (v | v << 3) & 0x11111111u;
}

void ng_c_pack(uint8_t *c, uint32_t size)
{
    uint8_t t[128];
    for (uint32_t at = 0; at + 128 <= size; at += 128)
    {
        memcpy(t, c + at, 128);
        for (int row = 0; row < 16; row++)
        {
            /* Darksoft's crom0 keeps MAME's tile layout - a row's left 8
             * pixels at 0x40 + 4 * row, its right 8 at 4 * row - but each
             * 4-byte group is C1's two bytes (planes 0, 1) then C2's (planes
             * 2, 3), where MAME's region interleaves them C1, C2, C1, C2: so
             * the planes are bytes 0-3 in order (checked against MAME's C1-C4
             * CRCs, androdun and aof). */
            const uint8_t *l = &t[0x40 + 4 * row], *r = &t[4 * row];
            const uint32_t lo = spread8(l[0]) | spread8(l[1]) << 1 | spread8(l[2]) << 2 | spread8(l[3]) << 3;
            const uint32_t hi = spread8(r[0]) | spread8(r[1]) << 1 | spread8(r[2]) << 2 | spread8(r[3]) << 3;
            uint8_t *d = c + at + 8 * row;
            for (int b = 0; b < 4; b++)
            {
                d[b] = (uint8_t)(lo >> (8 * b));
                d[4 + b] = (uint8_t)(hi >> (8 * b));
            }
        }
    }
}

#ifdef NG_DRAWSTATS
uint64_t ng_ds[8]; /* entries, x off, not on line, empty row, full fast, full masked, shrunk, y-shrunk */
#define DS(i) (ng_ds[i]++)
#else
#define DS(i) ((void)0)
#endif
/* The sprites a row draws, in the line list's order: the walk along the
 * list (the chains, x, the zoom, the tile), as MAME, for each sprite on the
 * line the offset of its row's 8 bytes in the graphics (ng_c_pack) and how
 * it is drawn, packed: x | zoom_x << 9 | flip << 13 | palette << 16. */
typedef struct
{
    const uint16_t *list;
    int i, last, line;
    int y, x, rows, zoom_y, zoom_x;
    int mode;   /* WALK_DRAW, or a dry run: WALK_PAGER (ng_cpager_need()), WALK_TRACE */
    int strict; /* WALK_PAGER: the line is the picture's */
} walk_t;
#define WALK_DRAW 0
#define WALK_PAGER 1
#define WALK_TRACE 2
/* where the pager's dry runs put the rows they see (ng_cpager_need(), or a
 * check's collector) */
static void (*dry_sink)(uint32_t ofs, int must) = ng_cpager_need;

static inline __attribute__((always_inline)) void walk_start(walk_t *w, int line)
{
    /* the line's list (parse_sprites()), and as MAME the entry after its
     * last sprite too (sprite 0) */
    const int slot = line & (RING - 1);
    w->list = ring_list[slot];
    const int count = ring_n[slot];
    int last = count - 1;
    if (last == 0 && w->list[0] == 0)
        last = -1;
    if (last != MAX_PER_LINE - 1)
        last++;
    w->last = last;
    w->i = 0;
    w->line = line;
    w->y = w->x = w->rows = w->zoom_y = w->zoom_x = 0;
    w->mode = WALK_DRAW;
    w->strict = 0;
}

/* the next sprite on the line: 0 when there is none */
/* xm: pixels more left and right taken as shown (the paging study's dry
 * run; 0 everywhere else) */
static inline __attribute__((always_inline)) int walk_next(walk_t *w, uint32_t *ofs_out, uint32_t *ent_out, int xm)
{
    const int line = w->line;
    while (w->i <= w->last)
    {
        const int n = w->list[w->i++] & 0x1ff;
        const uint16_t yc = ng.vram[NG_VR_HI_AT(0x8200 | n)];
        const uint16_t zc = ng.vram[NG_VR_HI_AT(0x8000 | n)];
        if (yc & 0x40)
        {
            w->x = (w->x + w->zoom_x + 1) & 0x1ff;
            w->zoom_x = (zc >> 8) & 0x0f;
        }
        else
        {
            w->y = 0x200 - (yc >> 7);
            w->x = ng.vram[NG_VR_HI_AT(0x8400 | n)] >> 7;
            w->zoom_y = zc & 0xff;
            w->zoom_x = (zc >> 8) & 0x0f;
            w->rows = yc & 0x3f;
        }
        const int x = w->x, zoom_y = w->zoom_y;
        DS(0);
        if (x >= 0x140 + xm && x <= 0x1f0 - xm)
        {
            DS(1);
            continue;
        }
        if (!on_line(line, w->y, w->rows))
        {
            DS(2);
            continue;
        }
        if (zoom_y != 0xff)
            DS(7);
        const int sprite_line = (line - w->y) & 0x1ff;
        int zoom_line = sprite_line & 0xff;
        int invert = (sprite_line >> 8) & 1;
        if (invert)
            zoom_line ^= 0xff;
        if (w->rows > 0x20)
        {
            zoom_line = zoom_line % ((zoom_y + 1) << 1);
            if (zoom_line > zoom_y)
            {
                zoom_line = ((zoom_y + 1) << 1) - 1 - zoom_line;
                invert = !invert;
            }
        }
        /* L0 maps each line to itself at full size (the table in flash is
         * read only for shrunk sprites) */
        const uint8_t yt = zoom_y == 0xff ? (uint8_t)zoom_line : ng_l0[(zoom_y << 8) | zoom_line];
        int sprite_y = yt & 0x0f;
        int tile = yt >> 4;
        if (invert)
        {
            sprite_y ^= 0x0f;
            tile ^= 0x1f;
        }
        const unsigned offs = ((unsigned)n << 6) | ((unsigned)tile << 1);
        const uint16_t attr = ng.vram[offs + 1];
        uint32_t code = (((uint32_t)attr << 12) & 0xf0000) | ng.vram[offs];
        if (!ng.anim_disabled)
        {
            if (attr & 0x08)
                code = (code & ~0x07u) | (ng.anim_counter & 0x07);
            else if (attr & 0x04)
                code = (code & ~0x03u) | (ng.anim_counter & 0x03);
        }
        if (attr & 0x02)
            sprite_y ^= 0x0f;
        const uint32_t romaddr = ((code << 8) | ((uint32_t)sprite_y << 4)) & ng.c_mask;
#ifdef NG_TRACE
        if (trace_on)
            trace_tile(romaddr >> 8);
#endif
        /* the row's 16 pixels, packed (ng_c_pack): 8 bytes */
        const uint32_t ofs = romaddr >> 1;
        if (ofs + 8 > ng.rom.c_size)
            continue; /* past the graphics: transparent */
        if (w->mode != WALK_DRAW)
        {
            /* a dry run: nothing drawn; the pager's needs the row's page,
             * the picture's when the line and the sprite are shown */
            if (w->mode == WALK_PAGER && ofs >= ng.rom.c_split)
                dry_sink(ofs, w->strict && !(x >= 0x140 && x <= 0x1f0));
            continue;
        }
        uint32_t at = ofs;
        if (ng_cpager_active && ofs >= ng.rom.c_split && !ng_cpager_map(ofs, &at))
            continue; /* its page is not here (asked for): transparent */
        *ofs_out = at;
        *ent_out = (uint32_t)x | (uint32_t)w->zoom_x << 9 | (uint32_t)(attr & 1) << 13 | (uint32_t)(attr >> 8) << 16;
        return 1;
    }
    return 0;
}

/* A dry run over the picture's lines and m more on each side, and m more
 * pixels left and right: the tiles the picture would show from the video
 * RAM as it is now, each line listed (as parse_sprites(), from a list of its
 * own) and walked (walk_next() in `mode`), nothing of the machine's or the
 * drawing's state touched. */
static void dry_run(int mode, int m)
{
    uint16_t list[MAX_PER_LINE + 1];
    for (int line = NG_PIC_TOP - m; line < NG_PIC_TOP + NG_H + m; line++)
    {
        int y = 0, rows = 0, count = 0;
        for (int n = 0; n < MAX_SPRITES && count < MAX_PER_LINE; n++)
        {
            const uint16_t yc = ng.vram[NG_VR_HI_AT(0x8200 | n)];
            if (!(yc & 0x40))
            {
                y = 0x200 - (yc >> 7);
                rows = yc & 0x3f;
            }
            if (rows != 0 && on_line(line, y, rows))
                list[count++] = (uint16_t)n;
        }
        list[count] = 0;
        walk_t w;
        w.list = list;
        int last = count - 1;
        if (last == 0 && list[0] == 0)
            last = -1;
        if (last != MAX_PER_LINE - 1)
            last++;
        w.last = last;
        w.i = 0;
        w.line = line;
        w.y = w.x = w.rows = w.zoom_y = w.zoom_x = 0;
        w.mode = mode;
        w.strict = line >= NG_PIC_TOP && line < NG_PIC_TOP + NG_H;
        uint32_t ofs, ent;
        while (walk_next(&w, &ofs, &ent, m))
            ;
    }
}

#ifdef NG_TRACE
/* The paging study's dry runs, into a set of the trace */
static void trace_predict(int set, int m)
{
    trace_into = set;
    dry_run(WALK_TRACE, m);
    trace_into = NG_TRACE_DRAWN;
}

/* at the picture's first line start (before it is handed over) */
static void trace_frame_start(void)
{
    if (!trace_on)
        return;
    trace_predict(NG_TRACE_FORESEEN, 0);
    trace_predict(NG_TRACE_MARGIN, NG_TRACE_MARGIN_PX);
}
#endif

/* where a row's 8 bytes are (flash or PSRAM) */
static inline const uint8_t *c_row(uint32_t ofs)
{
    return ofs < ng.rom.c_split ? &ng.rom.c[ofs] : &ng.rom.c_hi[ofs - ng.rom.c_split];
}

/* one sprite's row (lo: its left 8 pixels, hi: its right 8; not both 0) */
static inline __attribute__((always_inline)) void draw_row(uint16_t *dst, const uint16_t *pens, uint32_t ent, uint32_t lo,
                                                           uint32_t hi)
{
    const int x = (int)(ent & 0x1ff);
    const int zoom_x = (int)((ent >> 9) & 15);
    const int flip = (int)((ent >> 13) & 1);
    const uint16_t *lp = &pens[(ent >> 16) << 4];
    if (zoom_x == 15)
    {
        /* full width, the usual case: 16 pixels from x, or from x - 0x200
         * when it wraps */
        const int col = x <= 0x1f0 ? x : x - 0x200;
        if (col >= 0 && col <= NG_W - 16)
        {
            uint16_t *d = &dst[col];
            ng.stats.c_rows++;
            /* unrolled: per pixel the nibble, its pen, the store (pixel k
             * of the row is nibble k % 8 of lo, then of hi; flipped it
             * goes to 15 - k) */
#define PX8(d, v, k0, dk)                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        d[(k0) + 0 * (dk)] = lp[(v) & 15];                                                                             \
        d[(k0) + 1 * (dk)] = lp[((v) >> 4) & 15];                                                                      \
        d[(k0) + 2 * (dk)] = lp[((v) >> 8) & 15];                                                                      \
        d[(k0) + 3 * (dk)] = lp[((v) >> 12) & 15];                                                                     \
        d[(k0) + 4 * (dk)] = lp[((v) >> 16) & 15];                                                                     \
        d[(k0) + 5 * (dk)] = lp[((v) >> 20) & 15];                                                                     \
        d[(k0) + 6 * (dk)] = lp[((v) >> 24) & 15];                                                                     \
        d[(k0) + 7 * (dk)] = lp[(v) >> 28];                                                                            \
    } while (0)
#define PXM1(d, v, k, sh)                                                                                              \
    do                                                                                                                 \
    {                                                                                                                  \
        const unsigned p_ = ((v) >> (sh)) & 15;                                                                        \
        if (p_)                                                                                                        \
            d[k] = lp[p_];                                                                                             \
    } while (0)
#define PXM8(d, v, k0, dk)                                                                                             \
    do                                                                                                                 \
    {                                                                                                                  \
        PXM1(d, v, (k0) + 0 * (dk), 0);                                                                                \
        PXM1(d, v, (k0) + 1 * (dk), 4);                                                                                \
        PXM1(d, v, (k0) + 2 * (dk), 8);                                                                                \
        PXM1(d, v, (k0) + 3 * (dk), 12);                                                                               \
        PXM1(d, v, (k0) + 4 * (dk), 16);                                                                               \
        PXM1(d, v, (k0) + 5 * (dk), 20);                                                                               \
        PXM1(d, v, (k0) + 6 * (dk), 24);                                                                               \
        PXM1(d, v, (k0) + 7 * (dk), 28);                                                                               \
    } while (0)
            /* no transparent pixel: no tests */
            if (!(((lo - 0x11111111u) & ~lo) & 0x88888888u) && !(((hi - 0x11111111u) & ~hi) & 0x88888888u))
            {
                DS(4);
                if (!flip)
                {
                    PX8(d, lo, 0, 1);
                    PX8(d, hi, 8, 1);
                }
                else
                {
                    PX8(d, lo, 15, -1);
                    PX8(d, hi, 7, -1);
                }
                return;
            }
            DS(5);
            if (!flip)
            {
                if (lo)
                    PXM8(d, lo, 0, 1);
                if (hi)
                    PXM8(d, hi, 8, 1);
            }
            else
            {
                if (lo)
                    PXM8(d, lo, 15, -1);
                if (hi)
                    PXM8(d, hi, 7, -1);
            }
            return;
        }
    }
    DS(6);
    {
        /* shrunk to zoom_x + 1 pixels, all on the line: the source
         * pixels from the table, no tests but transparency */
        const int nout = zoom_x + 1;
        if (x + nout <= NG_W)
        {
            const uint8_t *src = zoom_src[zoom_x];
            uint16_t *d = &dst[x];
            if (!flip)
            {
                for (int j = 0; j < nout; j++)
                {
                    const unsigned k = src[j];
                    const unsigned p = ((k & 8 ? hi : lo) >> ((k & 7) << 2)) & 15;
                    if (p)
                        d[j] = lp[p];
                }
            }
            else
            {
                for (int j = 0; j < nout; j++)
                {
                    const unsigned k = 15 - src[j];
                    const unsigned p = ((k & 8 ? hi : lo) >> ((k & 7) << 2)) & 15;
                    if (p)
                        d[j] = lp[p];
                }
            }
            return;
        }
    }
    uint8_t pen[16];
    for (int k = 0; k < 8; k++)
    {
        pen[k] = (uint8_t)((lo >> (4 * k)) & 15);
        pen[8 + k] = (uint8_t)((hi >> (4 * k)) & 15);
    }
    unsigned zx = zoom_x_tables[zoom_x];
    if (x <= 0x1f0)
    {
        int col = x;
        for (int k = 0; k < 16; k++)
        {
            if (zx & 0x8000)
            {
                const uint8_t p = pen[flip ? 15 - k : k];
                if (p && col < NG_W)
                    dst[col] = lp[p];
                col++;
            }
            zx = (zx << 1) & 0xffff;
            if (!zx)
                break;
        }
    }
    else
    {
        int xx = x;
        for (int k = 0; k < 16; k++)
        {
            if (zx & 0x8000)
            {
                if (xx >= 0x200)
                {
                    const uint8_t p = pen[flip ? 15 - k : k];
                    const int col = xx - 0x200;
                    if (p && col < NG_W)
                        dst[col] = lp[p];
                }
                xx++;
            }
            zx = (zx << 1) & 0xffff;
            if (!zx)
                break;
        }
    }
}

/* sprites i .. end - 1 of a row: their rows (8 bytes each) and how they
 * are drawn (walk_next()) */
static void NG_HOT(draw_rows)(uint16_t *dst, const uint16_t *pens, const uint32_t *ent, const uint32_t *rows, int i,
                              int end)
{
    for (; i < end; i++)
    {
        const uint32_t lo = rows[2 * i], hi = rows[2 * i + 1];
        if (!(lo | hi))
        {
            DS(3);
            continue;
        }
        draw_row(dst, pens, ent[i], lo, hi);
    }
}

/* the row's sprites, read where their graphics are (8 at a time) */
static void NG_HOT(draw_sprites)(int line, uint16_t *dst, const uint16_t *pens)
{
    walk_t w;
    walk_start(&w, line);
    uint32_t ofs, ent[8], rows[16];
    int k = 0;
    while (walk_next(&w, &ofs, &ent[k], 0))
    {
        const uint32_t *p = (const uint32_t *)(const void *)c_row(ofs);
        rows[2 * k] = p[0];
        rows[2 * k + 1] = p[1];
        if (++k == 8)
        {
            draw_rows(dst, pens, ent, rows, 0, 8);
            k = 0;
        }
    }
    draw_rows(dst, pens, ent, rows, 0, k);
}

/* --- The rows fetched ahead -------------------------------------------------------- */

/* pico-neogeo: read where they are, the rows' graphics (flash, PSRAM) made
 * the drawing wait for each (Metal Slug: ~6,600 rows a frame, the most
 * waited-for line of it), and pushed the 68000's and the Z80's code out of
 * the cache. So with ng_set_sprite_fetch() each line start's row has a
 * stage F before its D: in order, once its line start is handed over (the
 * video state D sees), the walk along its list, which keeps the sprites on
 * the line in a buffer (line start n's in n % FBUF) and starts the chain of
 * their rows' copies there (ng_fetch.c); D draws each sprite once its row
 * has landed. F runs as soon as it can, D waits for the display (the
 * board's row_ok), so the rows are mostly there by then. */
#define FBUF 4
/* The chain's sources (it reads one past its last) share the words its rows
 * land in: source i is word FSRC + i, read before row i's copy, and the
 * copies before it reach only word 2i - 1 < FSRC + i. */
#define FSRC (NG_FETCH_MAX + 1)
typedef struct
{
    uint32_t w[2 * NG_FETCH_MAX + 2]; /* row i: words 2i, 2i + 1 */
    uint32_t ent[NG_FETCH_MAX];       /* as walk_next() */
    int n;
} fbuf_t;
static fbuf_t *fbufs; /* FBUF, or NULL: the rows read where they are */
static volatile uint8_t fb_busy[FBUF];

/* --- The sprites' video RAM writes, logged ----------------------------------------- */

/* With the rows fetched ahead, the sprites' video RAM (SCB1-SCB4) is read
 * only by the stages L and F, which go in order under the list lock (D
 * draws from F's buffer). So a write of the 68000's there need not wait for
 * the rows handed over to be drawn (which wait for the display, Metal Slug
 * writing ~700 words a frame mid-picture): it is logged with the line start
 * from which on it shows (vid_post then), and the lock holder applies it
 * once L and F of the line starts before it are done, before L or F of that
 * one (vlog_apply()). The 68000 reads the video RAM only through the read
 * buffer, which waits for the log first (ng_vram_read_buffer()). The fix
 * layer (D reads it), the line lists (L writes them) and the rest are
 * written as before, once the rows handed over are drawn; so is a write
 * with the log full. */
#ifndef VLOG_MAX
#define VLOG_MAX 512u /* entries */
#endif
#define VLOG_MIN 64u
#define VLOG_ENTRY (sizeof(uint32_t) + sizeof(uint16_t))
/* the words with a write in the log, a bit for eight words of SCB1 and
 * SCB2-SCB4: set as the write is logged, cleared once the log is seen empty
 * (vlog_forget()); both by the 68000's core, the log's only writer, so a set
 * bit can be stale (the write applied), a clear one cannot */
#ifndef VLOG_GROUP
#define VLOG_GROUP 3 /* log2 of the words a bit stands for: 8 (as good as 2 or 1) */
#endif
#define VLOG_BITS ((0x7000u + 0x600u) >> VLOG_GROUP)
#define VLOG_BITS_BYTES (VLOG_BITS / 8u)
static uint32_t vlog_cap; /* entries, VLOG_MIN .. VLOG_MAX (ng_set_sprite_fetch()) */
static volatile uint32_t list_lock; /* L and F, the chains, the log: one holder at a time */
static uint32_t *vlog_w;  /* address << 16 | value */
static uint16_t *vlog_st; /* the line start (count, low 16 bits) it shows from */
static volatile uint32_t vlog_head, vlog_tail;
static uint32_t *vlog_bits;
static uint32_t vlog_known; /* the log's head when the bits were last cleared */

static inline int vlog_logged(uint16_t a)
{
    return a < 0x7000 || (a >= 0x8000 && a < 0x8600); /* SCB1, SCB2-SCB4 */
}

/* a logged word's bit */
static inline unsigned vlog_bit(uint16_t a)
{
    return (a < 0x7000 ? a : 0x7000u + (a - 0x8000u)) >> VLOG_GROUP;
}

/* the log applied up to its head h (seen by its writer): no bit is set */
static void NG_HOT(vlog_forget)(uint32_t h)
{
    if (h - vlog_known > vlog_cap)
        memset(vlog_bits, 0, VLOG_BITS_BYTES); /* the slots written over since */
    else
        for (uint32_t i = vlog_known; i != h; i++)
        {
            const unsigned b = vlog_bit((uint16_t)(vlog_w[i % vlog_cap] >> 16));
            vlog_bits[b >> 5] &= ~(1u << (b & 31));
        }
    vlog_known = h;
}

/* a write to a may be in the log still (the 68000's core) */
static bool NG_HOT(vlog_pending)(uint16_t a)
{
    if (!vlog_bits || !vlog_logged(a))
        return false;
    const unsigned b = vlog_bit(a);
    if (!(vlog_bits[b >> 5] & (1u << (b & 31))))
        return false;
    const uint32_t h = vlog_head;
    if (__atomic_load_n(&vlog_tail, __ATOMIC_ACQUIRE) != h)
        return true;
    vlog_forget(h);
    return false;
}

/* the next write logged shows from line start m on or before (L or F of m
 * must wait for it) */
static inline bool NG_HOT(vlog_blocks)(uint32_t m)
{
    const uint32_t t = vlog_tail;
    return t != __atomic_load_n(&vlog_head, __ATOMIC_ACQUIRE) &&
           (int16_t)(uint16_t)(vlog_st[t % vlog_cap] - (uint16_t)m) <= 0;
}

/* under the list lock: the writes that show from line start `upto` on or
 * before (all, with upto past them) */
static void NG_HOT(vlog_apply)(uint32_t upto, bool all)
{
    uint32_t t = vlog_tail;
    const uint32_t h = __atomic_load_n(&vlog_head, __ATOMIC_ACQUIRE);
    while (t != h && (all || (int16_t)(uint16_t)(vlog_st[t % vlog_cap] - (uint16_t)upto) <= 0))
    {
        const uint32_t e = vlog_w[t % vlog_cap];
        vram_put((uint16_t)(e >> 16), (uint16_t)e);
        t++;
    }
    __atomic_store_n(&vlog_tail, t, __ATOMIC_RELEASE);
}

/* once nothing handed over is pending (after the core's wait): the rest of
 * the log, which shows from the line starts not handed over yet */
static void NG_HOT(vlog_drain)(void)
{
    if (vlog_tail == __atomic_load_n(&vlog_head, __ATOMIC_ACQUIRE))
        return;
    uint32_t free_lock = 0;
    while (!__atomic_compare_exchange_n(&list_lock, &free_lock, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        free_lock = 0;
    vlog_apply(0, true);
    __atomic_store_n(&list_lock, 0u, __ATOMIC_RELEASE);
}

/* the 68000's write of v at a, if it is the log's to make (false: the
 * caller waits and writes it) */
static bool NG_HOT(vlog_write)(uint16_t a, uint16_t v)
{
    if (!fbufs || !ng.draw_wait || !vlog_logged(a))
        return false;
    ng_video_advance();
    const uint32_t post = ng.vid_post;
    const uint32_t h = vlog_head;
    const uint32_t used = h - __atomic_load_n(&vlog_tail, __ATOMIC_ACQUIRE);
    if (!used && vlog_known != h)
        vlog_forget(h);
    if (!used && __atomic_load_n(&ng.vid_listed, __ATOMIC_ACQUIRE) == post &&
        __atomic_load_n(&ng.vid_fetched, __ATOMIC_ACQUIRE) == post)
    {
        vram_put(a, v); /* nothing handed over reads it any more */
        return true;
    }
    if (used == vlog_cap)
    {
        ng.stats.vlog_full++;
        return false;
    }
    const unsigned b = vlog_bit(a);
    vlog_bits[b >> 5] |= 1u << (b & 31);
    vlog_w[h % vlog_cap] = (uint32_t)a << 16 | v;
    vlog_st[h % vlog_cap] = (uint16_t)post;
    __atomic_store_n(&vlog_head, h + 1, __ATOMIC_RELEASE);
    if (used + 1 > ng.stats.vlog_max)
        ng.stats.vlog_max = used + 1;
    return true;
}

uint32_t ng_sprite_fetch_bytes(void)
{
    return (uint32_t)(sizeof(fbuf_t) * FBUF + VLOG_BITS_BYTES + VLOG_MAX * VLOG_ENTRY);
}

uint32_t ng_sprite_fetch_min_bytes(void)
{
    return (uint32_t)(sizeof(fbuf_t) * FBUF + VLOG_BITS_BYTES + VLOG_MIN * VLOG_ENTRY);
}

/* F of line start n, which draws row `row` (false: its buffer is in use) */
static bool NG_HOT(stage_f)(uint32_t n, int row)
{
    if (row < 0)
        return true; /* no row: no buffer, no chain (fetch_advance()) */
    const int b = (int)(n % FBUF);
    if (__atomic_load_n(&fb_busy[b], __ATOMIC_ACQUIRE))
        return false;
    fbuf_t *f = &fbufs[b];
    walk_t w;
    walk_start(&w, row + NG_PIC_TOP);
    uint32_t ofs, ent;
    int k = 0;
    while (walk_next(&w, &ofs, &ent, 0))
    {
        f->ent[k] = ent;
        f->w[FSRC + k] = ng_fetch_src(c_row(ofs), ofs);
        k++;
    }
    f->w[FSRC + k] = ng_fetch_src(c_row(0), 0);
    f->n = k;
    /* the line's list is not read any more (D draws from the buffer) */
    __atomic_store_n(&ring_busy[(row + NG_PIC_TOP) & (RING - 1)], 0, __ATOMIC_RELEASE);
    fb_busy[b] = 1;
    return true;
}

static int NG_HOT(row_of_n)(uint32_t n);

/* the chains of the F's done started, in order, while the stream is free
 * (under the list lock) */
static void NG_HOT(fetch_advance)(void)
{
    for (;;)
    {
        const uint32_t m = ng.fetch_kicked;
        if (m == __atomic_load_n(&ng.vid_fetched, __ATOMIC_ACQUIRE) || ng_fetch_busy())
            return;
        fbuf_t *f = &fbufs[m % FBUF];
        const int go = row_of_n(m) >= 0 && f->n > 0;
        __atomic_store_n(&ng.fetch_chain, m, __ATOMIC_RELEASE);
        __sync_synchronize();
        if (go)
            ng_fetch_kick(f->w, &f->w[FSRC], f->n);
        __atomic_store_n(&ng.fetch_kicked, m + 1, __ATOMIC_RELEASE);
        if (go)
            return;
    }
}

/* how many of line start n's rows have landed (its F done), -1: its
 * chain is not started yet (or skipped: it has none) */
static int NG_HOT(fetch_landed)(uint32_t n, const fbuf_t *f)
{
    if ((int32_t)(__atomic_load_n(&ng.fetch_kicked, __ATOMIC_ACQUIRE) - n) <= 0)
    {
        uint32_t free_lock = 0;
        if (__atomic_compare_exchange_n(&list_lock, &free_lock, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        {
            fetch_advance();
            __atomic_store_n(&list_lock, 0u, __ATOMIC_RELEASE);
        }
        if ((int32_t)(__atomic_load_n(&ng.fetch_kicked, __ATOMIC_ACQUIRE) - n) <= 0)
            return -1;
    }
    /* started: done once a later chain is, else as far as the copies are */
    if (__atomic_load_n(&ng.fetch_chain, __ATOMIC_ACQUIRE) != n)
        return f->n;
    __sync_synchronize();
    const uint32_t *at = ng_fetch_landed();
    __sync_synchronize();
    if (__atomic_load_n(&ng.fetch_chain, __ATOMIC_ACQUIRE) != n)
        return f->n;
    const int k = (int)(at - f->w) / 2;
    return k < 0 ? 0 : k > f->n ? f->n : k;
}

/* D's sprites from line start n's buffer (and its buffer free only once
 * its chain is started or skipped: fetch_advance() reads it till then) */
static void NG_HOT(draw_sprites_fetched)(uint32_t n, uint16_t *dst, const uint16_t *pens)
{
    const fbuf_t *f = &fbufs[n % FBUF];
    const int cnt = f->n;
    int i = 0;
    for (;;)
    {
        const int avail = fetch_landed(n, f);
        __sync_synchronize();
        if (avail >= 0 && i >= cnt)
            break;
        if (avail <= i)
        {
            ng.stats.fetch_waits++;
            continue;
        }
        draw_rows(dst, pens, f->ent, f->w, i, avail);
        i = avail;
    }
}

/* --- The fix layer ---------------------------------------------------------------------- */

void ng_s_pack(uint8_t *s, uint32_t size)
{
    uint8_t t[32];
    for (uint32_t at = 0; at + 32 <= size; at += 32)
    {
        memcpy(t, s + at, 32);
        /* MAME's fix tiles: row y's pixel pairs (left pixel in the low
         * nibble) at 0x10 + y, 0x18 + y, y and 0x08 + y */
        for (int y = 0; y < 8; y++)
        {
            uint8_t *d = s + at + 4 * y;
            d[0] = t[0x10 + y];
            d[1] = t[0x18 + y];
            d[2] = t[y];
            d[3] = t[0x08 + y];
        }
    }
}

/* NG_FIX_BANK_GAROU: row y's bank. Rows take the bank of the last marker
 * (0x7500 + k: 0x0200, 0x7580 + k: 0xffnn, bank nn & 3) in 0x7500-0x753f,
 * a marker's row twice (MAME's garouoffsets, thanks to Mr K). */
static unsigned NG_HOT(fix_bank_garou)(int y)
{
    const uint16_t *v = &ng.vram[NG_VR_FIX_AT(0x7500)];
    const int want = (y - 2) & 31;
    unsigned bank = 0;
    for (int k = 0, n = 0; n < 32; k += 2)
    {
        if (v[k] == 0x0200 && (v[0x80 + k] & 0xff00) == 0xff00)
        {
            bank = v[0x80 + k] & 3;
            if (n++ == want)
                break;
        }
        if (n++ == want)
            break;
    }
    return bank ^ 3;
}

static void NG_HOT(draw_fix)(int line, uint16_t *dst, const uint16_t *pens)
{
    const uint16_t *vd = &ng.vram[NG_VR_FIX_AT(0x7000 | (line >> 3))];
    const uint32_t mask = ng.fix_mask;
    const uint8_t *const fix = ng.fix; /* the cartridge's, or the MVS BIOS's */
    /* the cartridge's fix banks (more than 128 KB of its tiles) */
    const int banked = ng.rom.fix_bank && fix == ng.rom.s && mask > 0x1ffffu ? ng.rom.fix_bank : 0;
    const uint32_t garou = banked == NG_FIX_BANK_GAROU ? fix_bank_garou(line >> 3) << 12 : 0;
    const uint16_t *kof = &ng.vram[NG_VR_FIX_AT(0x7500 + (((line >> 3) - 1) & 31))];
    for (int x = 0; x < 40; x++, vd += 0x20)
    {
        const uint16_t cp = *vd;
        uint32_t code = (cp & 0x0fff) + garou;
        if (banked == NG_FIX_BANK_KOF2000)
            code += (((kof[32 * (x / 6)] >> ((5 - x % 6) * 2)) & 3u) ^ 3u) << 12;
        /* the row's 8 pixels, packed (ng_s_pack): one aligned 4-byte read */
        uint32_t v = *(const uint32_t *)(const void *)&fix[((code << 5) | ((uint32_t)(line & 7) << 2)) & mask];
        if (!v)
            continue;
        const uint16_t *lp = &pens[(cp >> 12) << 4];
        uint16_t *d = &dst[x * 8];
        if (!(((v - 0x11111111u) & ~v) & 0x88888888u))
            PX8(d, v, 0, 1); /* no transparent pixel */
        else
            PXM8(d, v, 0, 1);
    }
}

/* --- The lines ------------------------------------------------------------------------------ */


#if NG_ROW_BUFFER
/* NG_ROW_BUFFER (the board's SPI LCD): the display reads the framebuffer at
 * any moment, a column at a time, and would show a row half drawn (its
 * background before the sprites and the fix layer are on it) as short
 * flashing stripes. A row is drawn here, in a buffer of the core drawing
 * it (two may draw at once), and copied into the framebuffer whole. */
static uint32_t NG_RAM_DATA row_buf[2][NG_W / 2];
#endif

static void NG_HOT(draw_line)(int line, uint32_t n)
{
    if (!ng.fb)
        return; /* no picture (ng_set_framebuffer()) */
#if NG_ROW_BUFFER
    uint16_t *const out = &ng.fb[(line - NG_PIC_TOP) * ng.fb_stride];
    uint16_t *dst = (uint16_t *)(void *)row_buf[ng_core_num() & 1];
#else
    uint16_t *dst = &ng.fb[(line - NG_PIC_TOP) * ng.fb_stride];
#endif
    const uint16_t *pens = ng.pens;
    /* the CD: FF0119 0 shows no picture (black), FF0111 and FF0115 hide
     * the sprites and the fix layer */
    const unsigned cdv = ng.rom.cd ? ng.cd.video : NG_CDV_VIDEO | NG_CDV_SPR | NG_CDV_FIX;
    const uint16_t bg = (cdv & NG_CDV_VIDEO) ? pens[0xfff] : 0;
    {
        /* NG_W pixels, two at a time (rows start word-aligned) */
        uint32_t *d32 = (uint32_t *)(void *)dst;
        const uint32_t bg2 = bg | (uint32_t)bg << 16;
        for (int i = 0; i < NG_W / 2; i++)
            d32[i] = bg2;
    }
    if (cdv & NG_CDV_VIDEO)
    {
        if (cdv & NG_CDV_SPR)
        {
            if (fbufs)
                draw_sprites_fetched(n, dst, pens);
            else
                draw_sprites(line, dst, pens);
        }
        if (cdv & NG_CDV_FIX)
        {
            NG_PROF_BEGIN();
            draw_fix(line, dst, pens);
            NG_PROF_END(NG_PROF_FIX);
        }
    }
#if NG_ROW_BUFFER
    {
        /* a word at a time (volatile: GCC would call memcpy, in flash,
         * which core 1 must not while core 0 writes flash) */
        volatile uint32_t *o = (volatile uint32_t *)(void *)out;
        const uint32_t *r = (const uint32_t *)(const void *)dst;
        for (int i = 0; i < NG_W / 2; i++)
            o[i] = r[i];
    }
#endif
}

/* The line starts that draw (or set up) a row: k = K_FIRST (line 16's,
 * its sprite list) .. NG_LINES (line 240's, row 223 drawn); the others do
 * nothing. Only these are counted (vid_base .. advances K_N a frame), and
 * only in frames that are drawn. */
#define K_FIRST (NG_LINES - NG_FRAME_LINE0 + NG_PIC_TOP)
#define K_N (NG_LINES - K_FIRST + 1)

/* the line start a count stands for (vid_base is a multiple of K_N) */
static inline int k_of(uint32_t n)
{
    return (int)(n % K_N) + K_FIRST;
}

/* A line start k is two stages: L, the sprite list of its line (when that
 * is in the picture), and D, the row of the line before (from that line's
 * list, made at the line start before). L goes in order, by whoever holds
 * the list lock; D needs L of the line start before, and may run on both
 * cores at once for different rows. The counts: vid_listed (L done),
 * vid_claim (D taken), vid_done (D done, in any order). L waits while the
 * ring slot its list goes to is still in use. Everything handed over is the
 * same video state (the core waits for them before it changes it), so the
 * order D's rows are drawn in does not matter. */
static inline int NG_HOT(vpos_of_n)(uint32_t n)
{
    return ng_vpos_of(k_of(n) % NG_LINES);
}

/* L of line start n, if its slot is free (false: not yet) */
static bool NG_HOT(stage_l)(uint32_t n)
{
    const int vpos = vpos_of_n(n);
    if (vpos >= NG_PIC_TOP && vpos < NG_PIC_TOP + NG_H)
    {
        const int slot = vpos & (RING - 1);
        if (__atomic_load_n(&ring_busy[slot], __ATOMIC_ACQUIRE))
            return false;
        NG_PROF_BEGIN();
        parse_sprites(vpos);
        NG_PROF_END(NG_PROF_LIST);
        ring_busy[slot] = 1;
    }
    return true;
}

/* D of line start n */
static void NG_HOT(stage_d)(uint32_t n)
{
    const int vpos = vpos_of_n(n);
    const int prev = vpos == 0 ? NG_LINES - 1 : vpos - 1;
    if (prev >= NG_PIC_TOP && prev < NG_PIC_TOP + NG_H)
    {
        if (ng.row_hook)
            ng.row_hook(prev - NG_PIC_TOP);
        NG_PROF_BEGIN();
        draw_line(prev, n);
        NG_PROF_END(NG_PROF_DRAW);
        if (ng.row_drawn)
            ng.row_drawn(prev - NG_PIC_TOP);
        if (fbufs)
            __atomic_store_n(&fb_busy[n % FBUF], 0, __ATOMIC_RELEASE);
        else
            __atomic_store_n(&ring_busy[prev & (RING - 1)], 0, __ATOMIC_RELEASE);
    }
}

/* the row D of line start n draws, -1: none */
static int NG_HOT(row_of_n)(uint32_t n)
{
    const int vpos = vpos_of_n(n);
    const int prev = vpos == 0 ? NG_LINES - 1 : vpos - 1;
    return prev >= NG_PIC_TOP && prev < NG_PIC_TOP + NG_H ? prev - NG_PIC_TOP : -1;
}

int NG_HOT(ng_video_work)(int (*row_ok)(int row))
{
    const uint32_t post = __atomic_load_n(&ng.vid_post, __ATOMIC_ACQUIRE);
    /* L and F, in order (F once L of the line start before is done; the
     * chains started as the stream comes free) */
    uint32_t free_lock = 0;
    if ((ng.vid_listed != post ||
         (fbufs && (ng.vid_fetched != post || ng.fetch_kicked != ng.vid_fetched || vlog_head != vlog_tail))) &&
        __atomic_compare_exchange_n(&list_lock, &free_lock, 1u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
    {
        bool did = false;
        /* the writes logged that L and F before them are done with */
        if (fbufs)
            vlog_apply((int32_t)(ng.vid_fetched - ng.vid_listed) < 0 ? ng.vid_fetched : ng.vid_listed, false);
        const uint32_t n = ng.vid_listed;
        if (n != post && !(fbufs && vlog_blocks(n)) && stage_l(n))
        {
            __atomic_store_n(&ng.vid_listed, n + 1, __ATOMIC_RELEASE);
            did = true;
        }
        if (fbufs)
        {
            const uint32_t m = ng.vid_fetched;
            if (m != post && (int32_t)(ng.vid_listed - m) >= 0 && !vlog_blocks(m))
            {
                NG_PROF_BEGIN();
                const bool f = stage_f(m, row_of_n(m));
                NG_PROF_END(NG_PROF_LIST);
                if (f)
                {
                    __atomic_store_n(&ng.vid_fetched, m + 1, __ATOMIC_RELEASE);
                    did = true;
                }
            }
            fetch_advance();
        }
        __atomic_store_n(&list_lock, 0u, __ATOMIC_RELEASE);
        if (did)
            return 1;
    }
    /* D: the next one, once L of the line start before is done (and its F) */
    uint32_t n = __atomic_load_n(&ng.vid_claim, __ATOMIC_ACQUIRE);
    if (n == post || (int32_t)(__atomic_load_n(&ng.vid_listed, __ATOMIC_ACQUIRE) - n) < 0)
        return 0;
    if (fbufs && (int32_t)(__atomic_load_n(&ng.vid_fetched, __ATOMIC_ACQUIRE) - n) <= 0)
        return 0;
    const int row = row_of_n(n);
    if (row >= 0 && row_ok && !row_ok(row))
        return 0;
    if (!__atomic_compare_exchange_n(&ng.vid_claim, &n, n + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        return 0;
    stage_d(n);
    __atomic_fetch_add(&ng.vid_done, 1u, __ATOMIC_RELEASE);
    return 1;
}

int NG_HOT(ng_video_pending)(void)
{
    const uint32_t post = __atomic_load_n(&ng.vid_post, __ATOMIC_ACQUIRE);
    return (int)(post - __atomic_load_n(&ng.vid_done, __ATOMIC_ACQUIRE)) +
           (int)(post - __atomic_load_n(&ng.vid_listed, __ATOMIC_ACQUIRE));
}

/* inline: everything handed over, here */
static inline void NG_HOT(run_to_post)(uint32_t post)
{
    (void)post;
    while (ng_video_pending() > 0)
        ng_video_work(NULL);
}

/* The pager's look at the picture to come (ng_cpager.h), at its first
 * line: the pages it shows, and a margin of lines and pixels around it read
 * ahead. With the sprites' video RAM writes logged, the rows handed over are
 * drawn and the log applied first, so the video RAM is the 68000's.
 *
 * dry_run() walks each line as the drawing does: 288 lines of 381 sprites.
 * dry_columns() gives the same tiles (or a few more) column by column: the
 * sprites in number order, the chains' X as the walk makes it (a chain is
 * one block, on the same lines); of a column at full size tile k covers its
 * lines 16k .. 16k + 15, so its tiles shown follow from its Y; a shrunk one
 * is walked line by line over its own lines. Sprite 0 is walked once more at
 * the end of each line's list (walk_start()): as a column of its own, or,
 * chained, from each line's last sprite, which only the walk knows: then
 * dry_run() does the frame. The 96-sprites-a-line limit is not looked at
 * (the sprites past it ask for their pages too). */
#define CPAGER_MARGIN 32

/* the tiles (bits 0..31) of a column at Y y, `rows` high (0: every line),
 * shrunk to zoom_y, on the dry run's lines (*all) and the picture's (*pic) */
static void column_tiles(int y, int rows, int zoom_y, int m, uint32_t *all, uint32_t *pic)
{
    const int a = NG_PIC_TOP - m, len = NG_H + 2 * m;
    uint32_t t_all = 0, t_pic = 0;
    if (zoom_y == 0xff)
    {
        const int tiles = rows == 0 || rows >= 0x20 ? 32 : rows;
        for (int k = 0; k < tiles; k++)
        {
            /* the tile's first line, from the run's first and the picture's
             * (mod 512): it shows when it starts in them or 15 lines before */
            const int t0 = (y + 16 * k) & 0x1ff;
            const int d = (t0 - a) & 0x1ff, dp = (t0 - NG_PIC_TOP) & 0x1ff;
            if (d < len || d > 0x200 - 16)
            {
                t_all |= 1u << k;
                if (dp < NG_H || dp > 0x200 - 16)
                    t_pic |= 1u << k;
            }
        }
    }
    else
        for (int line = a; line < a + len; line++)
        {
            if (!on_line(line, y, rows))
                continue;
            /* as walk_next() */
            const int sprite_line = (line - y) & 0x1ff;
            int zoom_line = sprite_line & 0xff;
            int invert = (sprite_line >> 8) & 1;
            if (invert)
                zoom_line ^= 0xff;
            if (rows > 0x20)
            {
                zoom_line = zoom_line % ((zoom_y + 1) << 1);
                if (zoom_line > zoom_y)
                {
                    zoom_line = ((zoom_y + 1) << 1) - 1 - zoom_line;
                    invert = !invert;
                }
            }
            int tile = ng_l0[(zoom_y << 8) | zoom_line] >> 4;
            if (invert)
                tile ^= 0x1f;
            t_all |= 1u << tile;
            if (line >= NG_PIC_TOP && line < NG_PIC_TOP + NG_H)
                t_pic |= 1u << tile;
        }
    *all = t_all;
    *pic = t_pic;
}

/* column n's tiles to the sink */
static void dry_column(int n, int x, int y, int rows, int zoom_y, int m)
{
    if (x >= 0x140 + m && x <= 0x1f0 - m)
        return; /* not shown */
    const int shown = !(x >= 0x140 && x <= 0x1f0);
    uint32_t all, pic;
    column_tiles(y, rows, zoom_y, m, &all, &pic);
    for (; all; all &= all - 1)
    {
        const int tile = __builtin_ctz(all);
        const unsigned offs = ((unsigned)n << 6) | ((unsigned)tile << 1);
        const uint16_t attr = ng.vram[offs + 1];
        uint32_t code = (((uint32_t)attr << 12) & 0xf0000) | ng.vram[offs];
        if (!ng.anim_disabled)
        {
            if (attr & 0x08)
                code = (code & ~0x07u) | (ng.anim_counter & 0x07);
            else if (attr & 0x04)
                code = (code & ~0x03u) | (ng.anim_counter & 0x03);
        }
        const uint32_t ofs = ((code << 8) & ng.c_mask) >> 1; /* its first row */
        if (ofs + 128 > ng.rom.c_size || ofs < ng.rom.c_split)
            continue;
        dry_sink(ofs, shown && ((pic >> tile) & 1));
    }
}

/* 0: sprite 0 is chained (dry_run() does the frame) */
static int dry_columns(int m)
{
    const uint16_t yc0 = ng.vram[NG_VR_HI_AT(0x8200)];
    if (yc0 & 0x40)
        return 0;
    int y = 0, rows = 0, zoom_y = 0, x = 0, zoom_x = 0;
    for (int n = 0; n < MAX_SPRITES; n++)
    {
        const uint16_t yc = ng.vram[NG_VR_HI_AT(0x8200 | n)];
        const uint16_t zc = ng.vram[NG_VR_HI_AT(0x8000 | n)];
        if (yc & 0x40)
        {
            x = (x + zoom_x + 1) & 0x1ff;
            zoom_x = (zc >> 8) & 0x0f;
        }
        else
        {
            y = 0x200 - (yc >> 7);
            x = ng.vram[NG_VR_HI_AT(0x8400 | n)] >> 7;
            zoom_y = zc & 0xff;
            zoom_x = (zc >> 8) & 0x0f;
            rows = yc & 0x3f;
        }
        if (rows)
            dry_column(n, x, y, rows, zoom_y, m);
    }
    /* sprite 0 at the end of each line's list, a column of its own (rows 0:
     * on every line) */
    const uint16_t zc0 = ng.vram[NG_VR_HI_AT(0x8000)];
    dry_column(0, ng.vram[NG_VR_HI_AT(0x8400)] >> 7, 0x200 - (yc0 >> 7), yc0 & 0x3f, zc0 & 0xff, m);
    return 1;
}

static uint32_t dry_exact_runs; /* frames dry_run() did (sprite 0 chained) */
uint32_t ng_video_dry_exact_runs(void)
{
    return dry_exact_runs;
}

#ifdef NG_TRACE
/* The host's check (NG_DRYCHECK=1 in the environment): each frame both dry
 * runs, the columns' tiles a superset of the walk's. */
#include <stdio.h>
static int dc_on = -1;
static uint8_t *dc_map;    /* per tile: bit 0/1 the walk's (seen, picture), 4/5 the columns' */
static uint32_t *dc_touch; /* the tiles marked */
static uint32_t dc_n, dc_cap, dc_missing, dc_missing_pic, dc_extra, dc_frames;
static int dc_shift;
static void dc_mark(uint32_t ofs, int must)
{
    const uint32_t t = ofs >> 7;
    if (!dc_map[t] && dc_n < dc_cap)
        dc_touch[dc_n++] = t;
    dc_map[t] |= (uint8_t)((must ? 3 : 1) << dc_shift);
}
static void dc_check(int m)
{
    if (dc_on < 0)
    {
        const char *e = getenv("NG_DRYCHECK");
        dc_on = e && *e == '1';
        if (dc_on)
        {
            dc_map = calloc(ng.rom.c_size / 128 + 1, 1);
            dc_cap = 1u << 20;
            dc_touch = malloc(dc_cap * sizeof(uint32_t));
        }
    }
    if (!dc_on)
        return;
    dc_n = 0;
    dry_sink = dc_mark;
    dc_shift = 0;
    dry_run(WALK_PAGER, m);
    dc_shift = 4;
    if (!dry_columns(m))
        dry_run(WALK_PAGER, m);
    dry_sink = ng_cpager_need;
    for (uint32_t i = 0; i < dc_n; i++)
    {
        const uint8_t v = dc_map[dc_touch[i]];
        if ((v & 1) && !(v & 0x10))
            dc_missing++;
        if ((v & 2) && !(v & 0x20))
            dc_missing_pic++;
        if ((v & 0x10) && !(v & 1))
            dc_extra++;
        dc_map[dc_touch[i]] = 0;
    }
    dc_frames++;
}
void ng_video_dry_check_report(void)
{
    if (dc_on > 0)
        printf("dry check: %u frames; tiles the walk saw and the columns did not: %u (%u of the picture's); "
               "the columns' more: %u\n",
               dc_frames, dc_missing, dc_missing_pic, dc_extra);
}
#endif

static void cpager_frame(void)
{
    if (fbufs)
    {
        if (ng.draw_wait && ng_video_pending() > 0)
            ng.draw_wait();
        __sync_synchronize();
        vlog_drain();
    }
#ifdef NG_TRACE
    dc_check(CPAGER_MARGIN);
#endif
    ng_cpager_frame_begin();
    if (!dry_columns(CPAGER_MARGIN))
    {
        dry_exact_runs++;
        dry_run(WALK_PAGER, CPAGER_MARGIN);
    }
    ng_cpager_frame_end();
}

/* the line starts due by now handed over, or drawn */
void NG_HOT(ng_video_advance)(void)
{
    if (!ng.draw_on)
        return;
    const uint32_t rel = (uint32_t)(ng_now() - ng.frame_t0);
    int due = (int)(rel / NG_LINE_CYCLES); /* line starts 1 .. due have passed */
    if (due > NG_LINES)
        due = NG_LINES;
    if (due < K_FIRST)
        return;
    const uint32_t post = ng.vid_base + (uint32_t)(due - K_FIRST + 1);
    if ((int32_t)(post - ng.vid_post) <= 0)
        return;
    if (ng.vid_post == ng.vid_base)
    {
#ifdef NG_TRACE
        trace_frame_start();
#endif
        if (ng_cpager_active)
        {
            cpager_frame();
            if (!ng.draw_on)
                return; /* the hold made the frame late: not drawn (ng_set_draw()) */
        }
    }
    if (ng.draw_wait)
    {
        __sync_synchronize(); /* what the rows show, before they are handed over */
        ng.vid_post = post;
        if (ng.draw_tick)
            ng.draw_tick();
        return;
    }
    ng.vid_post = post;
    run_to_post(post);
}

/* before a change to the picture: the rows due drawn */
void NG_HOT(ng_video_sync)(void)
{
    ng_video_advance();
    if (ng.draw_wait && ng_video_pending() > 0)
    {
        ng.draw_wait();
        __sync_synchronize();
    }
    if (fbufs)
        vlog_drain();
}

void ng_video_frame_end(void)
{
    if (!ng.draw_on)
        return;
    const uint32_t end = ng.vid_base + K_N;
    if (ng.vid_post == ng.vid_base)
    {
#ifdef NG_TRACE
        trace_frame_start();
#endif
        if (ng_cpager_active)
        {
            cpager_frame();
            if (!ng.draw_on)
                return; /* as in ng_video_advance() */
        }
    }
    if (ng.draw_wait)
    {
        __sync_synchronize();
        ng.vid_post = end;
        if (ng_video_pending() > 0)
            ng.draw_wait();
        __sync_synchronize();
        if (fbufs)
            vlog_drain();
    }
    else
    {
        ng.vid_post = end;
        run_to_post(end);
    }
    ng.vid_base = end;
}

/* the next line start not handed over yet, K_FIRST .. NG_LINES + 1 */
int NG_HOT(ng_video_next_k)(void)
{
    return (int)(ng.vid_post - ng.vid_base) + K_FIRST;
}

int ng_set_sprite_fetch(void *mem, uint32_t bytes)
{
    if (mem && bytes < ng_sprite_fetch_min_bytes())
        mem = NULL;
    if (mem && !ng_fetch_init())
        mem = NULL;
    if (mem)
        ng_fetch_reset();
    /* nothing in flight (a game's start): F starts where L is */
    for (int i = 0; i < FBUF; i++)
        fb_busy[i] = 0;
    ng.vid_fetched = ng.fetch_kicked = ng.vid_listed;
    ng.fetch_chain = ng.vid_listed - 1;
    vlog_head = vlog_tail = vlog_known = 0;
    vlog_bits = mem ? (uint32_t *)(void *)((uint8_t *)mem + sizeof(fbuf_t) * FBUF) : NULL;
    if (vlog_bits)
        memset(vlog_bits, 0, VLOG_BITS_BYTES);
    vlog_w = mem ? (uint32_t *)(void *)((uint8_t *)vlog_bits + VLOG_BITS_BYTES) : NULL;
    vlog_cap = mem ? (bytes - (uint32_t)(sizeof(fbuf_t) * FBUF) - VLOG_BITS_BYTES) / VLOG_ENTRY : 0;
    if (vlog_cap > VLOG_MAX)
        vlog_cap = VLOG_MAX;
    vlog_st = mem ? (uint16_t *)(void *)(vlog_w + vlog_cap) : NULL;
    fbufs = (fbuf_t *)mem;
    return mem != NULL;
}

void ng_set_draw_tick(void (*tick)(void))
{
    ng.draw_tick = tick;
}

void ng_set_draw_async(void (*wait)(void))
{
    ng.draw_wait = wait;
}

void ng_video_init(void)
{
    make_levels();
    ng.draw_on = 1;
}

void ng_set_row_drawn_hook(void (*hook)(int row))
{
    ng.row_drawn = hook;
}

void ng_set_row_hook(void (*hook)(int row))
{
    ng.row_hook = hook;
}

void ng_set_draw(int on)
{
    ng.draw_on = on ? 1 : 0;
}

void ng_video_reset(void)
{
    ng.vram_addr = ng.vram_mod = ng.vram_buf = 0;
    ng.vram_latched = 0;
    ng.anim_speed = ng.anim_disabled = ng.anim_counter = ng.anim_frame_counter = 0;
    ng_palette_refresh();
}
