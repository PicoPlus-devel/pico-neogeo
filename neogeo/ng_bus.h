/*
 * The 68000's bus: what Musashi reads and writes, inline, through page
 * tables (ng.c). Included by m68kconf.h, so every file of Musashi sees it.
 *
 *   - ng_rd and ng_wr: a page of 64 KB each, with a pointer to the words it
 *     reaches (the program, the BIOS, the work RAM and the palette for
 *     reading, the work RAM for writing; mirrored through an address mask)
 *     for the offsets lo..lo+span-1, or NULL; the rest goes to the slow
 *     side of ng.c (the I/O, the vectors while the BIOS's are in, the
 *     palette's writes, the memory card, bank switching).
 *   - ng_fetch_page: for instruction fetches in the first NG_FETCH_SPAN
 *     bytes (the program and its bank window), a page of 4 KB each. Above
 *     it (the BIOS, code in the work RAM), fetches go through ng_rd.
 * The memory is 16-bit words in the host's byte order, so a byte at address
 * A is at byte A ^ 1 of its word (both the host and the board are
 * little-endian).
 *
 * From pico-cps1's cps_bus.h.
 */
#ifndef NG_BUS_H
#define NG_BUS_H

#include <stdint.h>

#include "ng_port.h"

typedef struct
{
    const uint16_t *ptr; /* NULL: all of the page on the slow side */
    uint32_t mask;
    uint32_t lo, span;
} ng_page_t;

typedef struct
{
    uint16_t *ptr;
    uint32_t mask;
    uint32_t lo, span;
} ng_wpage_t;

/* 0x000000-0x2fffff: the program's first MB and its bank window */
#define NG_FETCH_SPAN 0x300000u
#define NG_FETCH_PAGES (NG_FETCH_SPAN >> 12)

extern ng_page_t ng_rd[256];
extern ng_wpage_t ng_wr[256];
extern const uint16_t *ng_fetch_page[NG_FETCH_PAGES];

/* musashi/m68kcpu.c: for the polling loop detector, the I/O changes and the
 * words of RAM written since its last check, with what they held then */
extern uint32_t ng_m68k_changes;
typedef struct
{
    uint16_t *p[16];
    uint16_t old[16];
    uint8_t n, overflow;
} ng_m68k_wlog_t;
extern ng_m68k_wlog_t ng_m68k_wlog;

/* a word about to change */
static inline NG_INLINE_HOT void ng_m68k_log(uint16_t *p)
{
    if (ng_m68k_wlog.overflow)
        return;
    for (int i = 0; i < ng_m68k_wlog.n; i++)
        if (ng_m68k_wlog.p[i] == p)
            return;
    if (ng_m68k_wlog.n == 16)
    {
        ng_m68k_wlog.overflow = 1;
        return;
    }
    ng_m68k_wlog.p[ng_m68k_wlog.n] = p;
    ng_m68k_wlog.old[ng_m68k_wlog.n++] = *p;
}

/* ng.c: the interrupt acknowledge, and the slow side of the bus */
int ng_m68k_int_ack(int level);
unsigned ng_m68k_read16_slow(unsigned a);
unsigned ng_m68k_read8_slow(unsigned a);
void ng_m68k_write16_slow(unsigned a, unsigned v);
void ng_m68k_write8_slow(unsigned a, unsigned v);

static inline NG_INLINE_HOT unsigned ng_m68k_read16(unsigned a)
{
    const ng_page_t *p = &ng_rd[(a >> 16) & 0xff];
    if (p->ptr && (a & 0xffff) - p->lo < p->span)
        return p->ptr[(a & p->mask) >> 1];
    return ng_m68k_read16_slow(a & 0xffffff);
}

static inline NG_INLINE_HOT unsigned ng_m68k_fetch16(unsigned a)
{
    a &= 0xffffff;
    if (a < NG_FETCH_SPAN)
        return ng_fetch_page[a >> 12][(a & 0xfff) >> 1];
    return ng_m68k_read16(a);
}

static inline NG_INLINE_HOT unsigned ng_m68k_fetch32(unsigned a)
{
    return (ng_m68k_fetch16(a) << 16) | ng_m68k_fetch16(a + 2);
}

static inline NG_INLINE_HOT unsigned ng_m68k_read8(unsigned a)
{
    const ng_page_t *p = &ng_rd[(a >> 16) & 0xff];
    if (p->ptr && (a & 0xffff) - p->lo < p->span)
        return ((const uint8_t *)p->ptr)[(a & p->mask) ^ 1];
    return ng_m68k_read8_slow(a & 0xffffff);
}

static inline NG_INLINE_HOT unsigned ng_m68k_read32(unsigned a)
{
    return (ng_m68k_read16(a) << 16) | ng_m68k_read16(a + 2);
}

static inline NG_INLINE_HOT void ng_m68k_write16(unsigned a, unsigned v)
{
    const ng_wpage_t *w = &ng_wr[(a >> 16) & 0xff];
    if (w->ptr && (a & 0xffff) - w->lo < w->span)
    {
        uint16_t *p = &w->ptr[(a & w->mask) >> 1];
        if (*p != (uint16_t)v)
        {
            ng_m68k_log(p);
            *p = (uint16_t)v;
        }
        return;
    }
    ng_m68k_write16_slow(a & 0xffffff, v & 0xffff);
}

static inline NG_INLINE_HOT void ng_m68k_write8(unsigned a, unsigned v)
{
    const ng_wpage_t *w = &ng_wr[(a >> 16) & 0xff];
    if (w->ptr && (a & 0xffff) - w->lo < w->span)
    {
        uint16_t *p = &w->ptr[(a & w->mask) >> 1];
        uint8_t *b = &((uint8_t *)p)[(a & 1) ^ 1];
        if (*b != (uint8_t)v)
        {
            ng_m68k_log(p);
            *b = (uint8_t)v;
        }
        return;
    }
    ng_m68k_write8_slow(a & 0xffffff, v & 0xff);
}

static inline NG_INLINE_HOT void ng_m68k_write32(unsigned a, unsigned v)
{
    ng_m68k_write16(a, v >> 16);
    ng_m68k_write16(a + 2, v & 0xffff);
}

#endif
