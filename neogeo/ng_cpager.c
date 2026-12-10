/*
 * The sprites' graphics paged in from the card: see ng_cpager.h.
 *
 * Tables (in the memory given, PSRAM on the board): each page's state (its
 * slot, or ABSENT, QUEUED_URGENT, QUEUED_AHEAD, INFLIGHT); per slot its page
 * and its stamp (the frame its page was last used in, low 16 bits) side by
 * side; the two queues of page numbers: the urgent one (the picture's pages,
 * pop-ins), kept until read, and the margin's, made anew by each frame's dry
 * run; a bit per page ever read (the statistics).
 *
 * In SRAM: the pager's own state and the drawing's lookup table (TLB): page
 * to slot, direct mapped, emptied at each frame's start and filled by the
 * dry run with the pages it finds here (and by pages read since), so the
 * rows the picture draws seldom read the state table. A row whose page is
 * not in it reads the table (and stamps the slot: used now).
 *
 * Who calls what (the board): the drawing (ng_cpager_map()) on either core,
 * everything else on core0. The drawing only reads the tables, stamps the
 * slots it uses and leaves the pages it missed in a short list of hints
 * (taken by the next ng_cpager_take()). A slot is given up only when its
 * stamp is two frames old; the dry run stamps every page the picture can
 * show, so only a page the game put in while the picture is drawn (a
 * pop-in's kind) can be given up while a row of it is read, which shows
 * that row wrong for that frame.
 */
#include "ng_cpager.h"

#include <string.h>

#include "ng_port.h"

#define ABSENT 0xffffu
#define QUEUED_URGENT 0xfffeu
#define QUEUED_AHEAD 0xfffdu
#define INFLIGHT 0xfffcu
#define MAX_SLOTS 0xfff0u
#define UQ 1024u /* urgent pages waiting */
#define AQ 1024u /* the margin's */
#define SCAN 64u /* slots looked at for the least recently used */
#define NONE 0xffffffffu
#define TLB 512u       /* the drawing's lookup table's entries */
#define POPQ 16u       /* pop-in hints between two takes */
#define TLB_EMPTY 0xffffffffu

int ng_cpager_active;

typedef struct
{
    uint32_t page, slot, urgent;
} inflight_t;

static struct
{
    uint8_t *mem;
    uint32_t c_size, c_split, shift, page, pages, slots;
    uint16_t *state; /* [pages] */
    uint16_t *slot;  /* [slots * 2]: the page (ABSENT: free, INFLIGHT), the stamp */
    uint16_t *uq, *aq;
    uint8_t *seen; /* [pages / 8 + 1] */
    uint32_t uhead, utail; /* uq[uhead % UQ] .. uq[(utail - 1) % UQ] */
    uint32_t ahead_n, ahead_i;
    inflight_t infl[NG_CPAGER_INFLIGHT];
    uint32_t ninfl, ninfl_urgent;
    uint32_t hand;
    volatile uint16_t now; /* the frame */
    uint32_t need_page;    /* need()'s last page */
    void (*hold)(void);
    ng_cpager_stats_t st;
} pg;

static uint32_t NG_RAM_DATA tlb[TLB];       /* page << 16 | slot */
static uint16_t NG_RAM_DATA popq[POPQ];     /* the pages the drawing missed */
static uint32_t NG_RAM_DATA popn;           /* how many (may pass POPQ) */
static uint32_t NG_RAM_DATA frame_popins;   /* rows missed in this frame */

#define PAGE_OF(s) pg.slot[(s) * 2]
#define STAMP(s) pg.slot[(s) * 2 + 1]

uint32_t ng_cpager_table_bytes(uint32_t c_size, uint32_t c_split, uint32_t page_shift, uint32_t slots)
{
    const uint32_t pages = (c_size - c_split + (1u << page_shift) - 1) >> page_shift;
    return pages * 2 + slots * 4 + (UQ + AQ) * 2 + pages / 8 + 8;
}

static void tlb_clear(void)
{
    for (uint32_t i = 0; i < TLB; i++)
        tlb[i] = TLB_EMPTY;
}

void ng_cpager_init(uint32_t c_size, uint32_t c_split, uint32_t page_shift, uint8_t *mem, uint32_t slots,
                    void *tables)
{
    void (*hold)(void) = pg.hold;
    ng_cpager_active = 0;
    memset(&pg, 0, sizeof(pg));
    pg.hold = hold;
    tlb_clear();
    popn = frame_popins = 0;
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
    pg.slot = pg.state + pg.pages;
    pg.uq = pg.slot + pg.slots * 2;
    pg.aq = pg.uq + UQ;
    pg.seen = (uint8_t *)(pg.aq + AQ);
    for (uint32_t p = 0; p < pg.pages; p++)
        pg.state[p] = ABSENT;
    for (uint32_t s = 0; s < pg.slots; s++)
    {
        PAGE_OF(s) = ABSENT;
        STAMP(s) = 0;
    }
    memset(pg.seen, 0, pg.pages / 8 + 1);
    pg.need_page = NONE;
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
    return frame_popins;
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

static inline void tlb_put(uint32_t p, uint32_t s)
{
    tlb[p & (TLB - 1)] = p << 16 | s;
}

static inline void tlb_drop(uint32_t p)
{
    if (tlb[p & (TLB - 1)] >> 16 == p)
        tlb[p & (TLB - 1)] = TLB_EMPTY;
}

int NG_HOT(ng_cpager_map)(uint32_t ofs, uint32_t *mapped)
{
    const uint32_t rel = ofs - pg.c_split, p = rel >> pg.shift;
    const uint32_t e = tlb[p & (TLB - 1)];
    uint32_t s;
    if (e >> 16 == p)
        s = e & 0xffff;
    else
    {
        s = pg.state[p];
        if (s >= INFLIGHT)
        {
            /* not here: a pop-in; a hint for core0 */
            __atomic_fetch_add(&pg.st.popin_rows, 1, __ATOMIC_RELAXED);
            if (__atomic_fetch_add(&frame_popins, 1, __ATOMIC_RELAXED) == 0)
                pg.st.popin_frames++;
            const uint32_t i = __atomic_fetch_add(&popn, 1, __ATOMIC_RELAXED);
            if (i < POPQ)
                popq[i] = (uint16_t)p;
            return 0;
        }
        STAMP(s) = pg.now; /* used: not given up before the frame after next */
    }
    *mapped = pg.c_split + (s << pg.shift) + (rel & (pg.page - 1));
    return 1;
}

void ng_cpager_frame_begin(void)
{
    pg.now++;
    pg.st.frames++;
    frame_popins = 0;
    pg.need_page = NONE;
    tlb_clear(); /* each page's first use in a frame stamps it: need(), or map() */
    /* the margin's queue anew: what is left of the last one not asked for */
    for (uint32_t i = pg.ahead_i; i < pg.ahead_n; i++)
        if (pg.state[pg.aq[i]] == QUEUED_AHEAD)
            pg.state[pg.aq[i]] = ABSENT;
    pg.ahead_n = pg.ahead_i = 0;
}

static inline void infl_urgent(uint32_t p)
{
    for (uint32_t i = 0; i < pg.ninfl; i++)
        if (pg.infl[i].page == p && !pg.infl[i].urgent)
        {
            pg.infl[i].urgent = 1; /* read for the margin, needed now: the hold waits for it */
            pg.ninfl_urgent++;
        }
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
        if (p != pg.need_page)
        {
            STAMP(s) = pg.now;
            tlb_put(p, s);
        }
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
        else if (s == INFLIGHT)
            infl_urgent(p);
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
    return pg.utail - pg.uhead + pg.ninfl_urgent;
}

uint32_t ng_cpager_waiting(void)
{
    return pg.utail - pg.uhead + pg.ahead_n - pg.ahead_i + pg.ninfl + (popn != 0);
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
        const uint32_t page = PAGE_OF(s);
        if (page == ABSENT)
            return s;
        const uint32_t age = (uint16_t)(pg.now - STAMP(s));
        if (age >= 2 && page != INFLIGHT && age > best_age)
        {
            best = s;
            best_age = age;
        }
        if (best != NONE && k + 1 >= SCAN)
            break;
    }
    if (best == NONE)
        return NONE;
    const uint32_t old = PAGE_OF(best);
    pg.state[old] = ABSENT;
    tlb_drop(old);
    if (old == pg.need_page)
        pg.need_page = NONE;
    PAGE_OF(best) = ABSENT;
    pg.st.evicted++;
    return best;
}

/* the drawing's hints: the pages it missed asked for */
static void take_hints(void)
{
    uint32_t n = popn;
    if (!n)
        return;
    if (n > POPQ)
        n = POPQ;
    for (uint32_t i = 0; i < n; i++)
    {
        const uint32_t p = popq[i];
        if (p < pg.pages && (pg.state[p] == ABSENT || pg.state[p] == QUEUED_AHEAD))
        {
            pg.st.asked_popin++;
            ask_urgent(p);
        }
    }
    popn = 0; /* a hint left in meanwhile is lost: asked for by the next miss or dry run */
}

int ng_cpager_take(uint32_t *page, uint8_t **dst, uint32_t *ofs, uint32_t *len)
{
    if (!ng_cpager_active)
        return 0;
    take_hints();
    if (pg.ninfl >= NG_CPAGER_INFLIGHT)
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
    PAGE_OF(s) = (uint16_t)INFLIGHT;
    STAMP(s) = pg.now;
    pg.infl[pg.ninfl++] = (inflight_t){p, s, (uint32_t)urgent};
    pg.ninfl_urgent += (uint32_t)urgent;
    *page = p;
    *dst = pg.mem + ((size_t)s << pg.shift);
    *ofs = pg.c_split + (p << pg.shift);
    *len = pg.c_size - *ofs < pg.page ? pg.c_size - *ofs : pg.page;
    return 1;
}

/* the page's entry in flight, taken out: its slot, or NONE */
static uint32_t infl_out(uint32_t page)
{
    for (uint32_t i = 0; i < pg.ninfl; i++)
        if (pg.infl[i].page == page)
        {
            const uint32_t s = pg.infl[i].slot;
            pg.ninfl_urgent -= pg.infl[i].urgent;
            pg.infl[i] = pg.infl[--pg.ninfl];
            return s;
        }
    return NONE;
}

void ng_cpager_filled(uint32_t page)
{
    const uint32_t s = infl_out(page);
    if (s == NONE)
        return;
    PAGE_OF(s) = (uint16_t)page;
    STAMP(s) = pg.now;
    pg.state[page] = (uint16_t)s;
    tlb_put(page, s);
    pg.st.read++;
    if (!(pg.seen[page >> 3] & (1u << (page & 7))))
    {
        pg.seen[page >> 3] |= (uint8_t)(1u << (page & 7));
        pg.st.used_pages++;
    }
}

void ng_cpager_failed(uint32_t page)
{
    const uint32_t s = infl_out(page);
    if (s == NONE)
        return;
    PAGE_OF(s) = ABSENT;
    pg.state[page] = ABSENT;
    pg.st.failed++;
}

void ng_cpager_unhold(void)
{
    /* the urgent pages given up (the card cannot read them): they pop in */
    for (; pg.uhead != pg.utail; pg.uhead++)
    {
        const uint32_t q = pg.uq[pg.uhead % UQ];
        if (pg.state[q] == QUEUED_URGENT)
            pg.state[q] = ABSENT;
    }
    for (uint32_t i = 0; i < pg.ninfl; i++)
        pg.infl[i].urgent = 0;
    pg.ninfl_urgent = 0;
}
