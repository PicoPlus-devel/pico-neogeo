/*
 * The sprites' graphics paged in from the card: see ng_cpager.h.
 *
 * Tables (in the memory given, PSRAM on the board): each page's state (its
 * slot, or ABSENT, QUEUED_URGENT, QUEUED_AHEAD, INFLIGHT), each slot's page,
 * each slot's stamp (the frame its page was last used in, low 16 bits), a
 * bit per page ever read (the statistics). Two queues of page numbers: the
 * urgent one (the picture's pages, pop-ins), kept until read, and the
 * margin's, made anew by each frame's dry run.
 */
#include "ng_cpager.h"

#include <string.h>

#define ABSENT 0xffffu
#define QUEUED_URGENT 0xfffeu
#define QUEUED_AHEAD 0xfffdu
#define INFLIGHT 0xfffcu
#define MAX_SLOTS 0xfff0u
#define UQ 1024u /* urgent pages waiting */
#define AQ 1024u /* the margin's */
#define SCAN 64u /* slots looked at for the least recently used */
#define NONE 0xffffffffu

int ng_cpager_active;

static struct
{
    uint8_t *mem;
    uint32_t c_size, c_split, shift, page, pages, slots;
    uint16_t *state;    /* [pages] */
    uint16_t *page_of;  /* [slots] (ABSENT: free) */
    uint16_t *stamp;    /* [slots] */
    uint8_t *seen;      /* [pages / 8 + 1] */
    uint16_t uq[UQ], aq[AQ];
    uint32_t uhead, utail; /* uq[uhead % UQ] .. uq[(utail - 1) % UQ] */
    uint32_t ahead_n, ahead_i;
    uint32_t inflight, inflight_urgent;
    uint32_t hand;
    uint16_t now; /* the frame */
    uint32_t last_page, last_base; /* map()'s last page and its slot's offset */
    uint32_t need_page;            /* need()'s last page */
    uint32_t frame_popins;
    void (*hold)(void);
    ng_cpager_stats_t st;
} pg;

uint32_t ng_cpager_table_bytes(uint32_t c_size, uint32_t c_split, uint32_t page_shift, uint32_t slots)
{
    const uint32_t pages = (c_size - c_split + (1u << page_shift) - 1) >> page_shift;
    return pages * 2 + slots * 4 + pages / 8 + 8;
}

void ng_cpager_init(uint32_t c_size, uint32_t c_split, uint32_t page_shift, uint8_t *mem, uint32_t slots,
                    void *tables)
{
    void (*hold)(void) = pg.hold;
    memset(&pg, 0, sizeof(pg));
    pg.hold = hold;
    ng_cpager_active = 0;
    if (!mem || !tables || !slots || page_shift < 11 || page_shift > 16 || c_split >= c_size ||
        (c_split & ((1u << page_shift) - 1)))
        return;
    pg.c_size = c_size;
    pg.c_split = c_split;
    pg.shift = page_shift;
    pg.page = 1u << page_shift;
    pg.pages = (c_size - c_split + pg.page - 1) >> page_shift;
    pg.slots = slots < MAX_SLOTS ? slots : MAX_SLOTS;
    if (pg.pages >= INFLIGHT)
        return;
    pg.state = (uint16_t *)tables;
    pg.page_of = pg.state + pg.pages;
    pg.stamp = pg.page_of + pg.slots;
    pg.seen = (uint8_t *)(pg.stamp + pg.slots);
    for (uint32_t p = 0; p < pg.pages; p++)
        pg.state[p] = ABSENT;
    for (uint32_t s = 0; s < pg.slots; s++)
    {
        pg.page_of[s] = ABSENT;
        pg.stamp[s] = 0;
    }
    memset(pg.seen, 0, pg.pages / 8 + 1);
    pg.inflight = NONE;
    pg.last_page = pg.need_page = NONE;
    pg.now = 2; /* the slots' stamps 0: free to give up at once */
    pg.mem = mem;
    ng_cpager_active = 1;
}

void ng_cpager_set_hold(void (*hold)(void))
{
    pg.hold = hold;
}

const ng_cpager_stats_t *ng_cpager_stats(void)
{
    return &pg.st;
}

uint32_t ng_cpager_frame_popins(void)
{
    return pg.frame_popins;
}

static void ask_urgent(uint32_t p)
{
    if (pg.utail - pg.uhead >= UQ)
    {
        pg.st.dropped++; /* asked again by the next dry run or row */
        return;
    }
    pg.uq[pg.utail++ % UQ] = (uint16_t)p;
    pg.state[p] = QUEUED_URGENT;
    const uint32_t w = pg.utail - pg.uhead + pg.ahead_n - pg.ahead_i;
    if (w > pg.st.queue_max)
        pg.st.queue_max = w;
}

int ng_cpager_map(uint32_t ofs, uint32_t *mapped)
{
    const uint32_t rel = ofs - pg.c_split, p = rel >> pg.shift;
    if (p == pg.last_page)
    {
        *mapped = pg.last_base + (rel & (pg.page - 1));
        return 1;
    }
    const uint16_t s = pg.state[p];
    if (s < INFLIGHT)
    {
        pg.stamp[s] = pg.now; /* used: not given up before the frame after next */
        pg.last_page = p;
        pg.last_base = pg.c_split + ((uint32_t)s << pg.shift);
        *mapped = pg.last_base + (rel & (pg.page - 1));
        return 1;
    }
    /* not here: a pop-in */
    pg.st.popin_rows++;
    if (!pg.frame_popins++)
        pg.st.popin_frames++;
    if (s == ABSENT || s == QUEUED_AHEAD)
    {
        pg.st.asked_popin++;
        ask_urgent(p);
    }
    return 0;
}

void ng_cpager_frame_begin(void)
{
    pg.now++;
    pg.st.frames++;
    pg.frame_popins = 0;
    pg.need_page = NONE;
    pg.last_page = NONE; /* each page's first use in a frame stamps it (map()) */
    /* the margin's queue anew: what is left of the last one not asked for */
    for (uint32_t i = pg.ahead_i; i < pg.ahead_n; i++)
        if (pg.state[pg.aq[i]] == QUEUED_AHEAD)
            pg.state[pg.aq[i]] = ABSENT;
    pg.ahead_n = pg.ahead_i = 0;
}

void ng_cpager_need(uint32_t ofs, int must)
{
    const uint32_t p = (ofs - pg.c_split) >> pg.shift;
    /* the same page again (a sprite's rows, line after line): the must's
     * once, then the margin's only when it was not must */
    if (p == pg.need_page && !must)
        return;
    const uint16_t s = pg.state[p];
    if (s < INFLIGHT)
    {
        pg.stamp[s] = pg.now;
        pg.need_page = p;
        return;
    }
    if (must)
    {
        pg.need_page = p;
        if (s == ABSENT || s == QUEUED_AHEAD)
        {
            pg.st.asked_must++;
            ask_urgent(p);
        }
        else if (s == INFLIGHT && pg.inflight != NONE && (pg.inflight & 0xffff) == p)
            pg.inflight_urgent = 1; /* read for the margin, needed now: the hold waits for it */
        return;
    }
    if (s == ABSENT)
    {
        if (pg.ahead_n >= AQ)
        {
            pg.st.dropped++;
            return;
        }
        pg.aq[pg.ahead_n++] = (uint16_t)p;
        pg.state[p] = QUEUED_AHEAD;
        pg.st.asked_ahead++;
        const uint32_t w = pg.utail - pg.uhead + pg.ahead_n - pg.ahead_i;
        if (w > pg.st.queue_max)
            pg.st.queue_max = w;
    }
}

void ng_cpager_frame_end(void)
{
    if (ng_cpager_urgent() && pg.hold)
    {
        pg.st.holds++;
        pg.hold();
    }
}

uint32_t ng_cpager_urgent(void)
{
    return pg.utail - pg.uhead + pg.inflight_urgent;
}

uint32_t ng_cpager_waiting(void)
{
    return pg.utail - pg.uhead + pg.ahead_n - pg.ahead_i + (pg.inflight != NONE);
}

/* a slot for a page: a free one, else the least recently used of the next
 * SCAN slots not used in this frame or the one before (more looked at when
 * none of them is); NONE when every slot is in use */
static uint32_t give_up_slot(void)
{
    uint32_t best = NONE, best_age = 0;
    for (uint32_t k = 0; k < pg.slots; k++)
    {
        const uint32_t s = pg.hand;
        pg.hand = pg.hand + 1 == pg.slots ? 0 : pg.hand + 1;
        if (pg.page_of[s] == ABSENT)
            return s;
        const uint32_t age = (uint16_t)(pg.now - pg.stamp[s]);
        if (age >= 2 && (pg.page_of[s] != INFLIGHT) && age > best_age)
        {
            best = s;
            best_age = age;
        }
        if (best != NONE && k + 1 >= SCAN)
            break;
    }
    if (best == NONE)
        return NONE;
    const uint32_t old = pg.page_of[best];
    pg.state[old] = ABSENT;
    if (old == pg.last_page)
        pg.last_page = NONE;
    if (old == pg.need_page)
        pg.need_page = NONE;
    pg.page_of[best] = ABSENT;
    pg.st.evicted++;
    return best;
}

int ng_cpager_take(uint32_t *page, uint8_t **dst, uint32_t *ofs, uint32_t *len)
{
    if (pg.inflight != NONE || !ng_cpager_active)
        return 0;
    uint32_t p = NONE;
    int urgent = 0;
    while (pg.uhead != pg.utail)
    {
        const uint32_t q = pg.uq[pg.uhead % UQ];
        if (pg.state[q] == QUEUED_URGENT)
        {
            p = q;
            urgent = 1;
            break;
        }
        pg.uhead++; /* read already, or given up */
    }
    while (p == NONE && pg.ahead_i < pg.ahead_n)
    {
        const uint32_t q = pg.aq[pg.ahead_i];
        if (pg.state[q] == QUEUED_AHEAD)
        {
            p = q;
            break;
        }
        pg.ahead_i++;
    }
    if (p == NONE)
        return 0;
    const uint32_t s = give_up_slot();
    if (s == NONE)
    {
        pg.st.no_slot++;
        return 0;
    }
    if (urgent)
        pg.uhead++;
    else
        pg.ahead_i++;
    pg.state[p] = INFLIGHT;
    pg.page_of[s] = (uint16_t)INFLIGHT;
    pg.stamp[s] = pg.now;
    pg.inflight = p | s << 16;
    pg.inflight_urgent = (uint32_t)urgent;
    *page = p;
    *dst = pg.mem + ((size_t)s << pg.shift);
    *ofs = pg.c_split + (p << pg.shift);
    *len = pg.c_size - *ofs < pg.page ? pg.c_size - *ofs : pg.page;
    return 1;
}

void ng_cpager_filled(uint32_t page)
{
    if (pg.inflight == NONE || (pg.inflight & 0xffff) != page)
        return;
    const uint32_t s = pg.inflight >> 16;
    pg.page_of[s] = (uint16_t)page;
    pg.stamp[s] = pg.now;
    pg.state[page] = (uint16_t)s;
    pg.inflight = NONE;
    pg.inflight_urgent = 0;
    pg.st.read++;
    if (!(pg.seen[page >> 3] & (1u << (page & 7))))
    {
        pg.seen[page >> 3] |= (uint8_t)(1u << (page & 7));
        pg.st.used_pages++;
    }
}

void ng_cpager_failed(uint32_t page)
{
    if (pg.inflight == NONE || (pg.inflight & 0xffff) != page)
        return;
    const uint32_t s = pg.inflight >> 16;
    pg.page_of[s] = ABSENT;
    pg.state[page] = ABSENT;
    pg.inflight = NONE;
    pg.inflight_urgent = 0;
    pg.st.failed++;
}
