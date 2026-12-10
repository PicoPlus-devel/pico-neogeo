/*
 * The sprites' graphics (the C ROMs) of a game whose graphics do not all fit
 * in memory: the first c_split bytes stay where they are (flash, PSRAM: the
 * static share), the rest is read from the card in pages of 2^page_shift
 * bytes into a cache of slots (PSRAM on the board) while the game runs.
 *
 * The drawing reads the graphics only through the sprite walk
 * (ng_video.c walk_next()), which translates each row's offset here
 * (ng_cpager_map()): the cache is the graphics' second part (ng_rom_t c_hi),
 * a row of slot s at c_split + s * page + its place in the page. A row whose
 * page is not here is drawn transparent and its page asked for (a pop-in).
 *
 * At the picture's first line the drawing looks at the video RAM as it is
 * then (a dry run over the picture's lines, and a margin of lines and pixels
 * around it): the pages the picture shows are needed (asked for first), the
 * margin's are read ahead in the card's spare time. When a page the picture
 * needs is not here, the machine holds (ng_cpager_set_hold()) until it is:
 * the emulated time does not move, so paging never changes what the machine
 * does, only when its pictures are ready and, by pop-ins, what they show.
 *
 * A slot is given up only when its page was not used in this frame or the
 * one before (the board's drawing and its rows fetched ahead may still read
 * the last frame's), the least recently used of the slots looked at.
 *
 * On the board the drawing (ng_cpager_map()) runs on either core; every
 * other call is core0's. Up to NG_CPAGER_INFLIGHT pages are read at a time
 * (the card's reader on core1 has them queued).
 */
#ifndef NG_CPAGER_H
#define NG_CPAGER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NG_CPAGER_INFLIGHT 8

/* the bytes ng_cpager_init() needs for its tables */
uint32_t ng_cpager_table_bytes(uint32_t c_size, uint32_t c_split, uint32_t page_shift, uint32_t slots);

/* The graphics of c_size bytes, c_split of them static (a multiple of the
 * page), the rest paged into mem, `slots` pages of 2^page_shift bytes
 * (11 .. 16); tables of ng_cpager_table_bytes(). mem NULL or no slots: off.
 * Called while nothing draws. */
void ng_cpager_init(uint32_t c_size, uint32_t c_split, uint32_t page_shift, uint8_t *mem, uint32_t slots,
                    void *tables);
extern int ng_cpager_active; /* ng_cpager_init() turned it on */

/* What the machine does while a page the picture needs is read: returns
 * once ng_cpager_urgent() is 0 (the board reads the card; the host
 * harness copies and counts the time). NULL: no hold (missing rows pop in). */
void ng_cpager_set_hold(void (*hold)(void));

/* The drawing (either core). Row offset ofs (>= c_split): 1 and its offset
 * in the cache (as the drawing reads the second part), or 0 when its page is
 * not here (asked for by the next ng_cpager_take()). */
int ng_cpager_map(uint32_t ofs, uint32_t *mapped);

/* The picture's first line: a new frame's dry run (ng_cpager_need() per
 * tile row seen, `must` for the picture's, 0 for the margin's), then its
 * end, which holds while a page the picture needs is not here. */
void ng_cpager_frame_begin(void);
void ng_cpager_need(uint32_t ofs, int must);
void ng_cpager_frame_end(void);

/* The reader, up to NG_CPAGER_INFLIGHT pages at a time. The pages asked for
 * urgently (the picture's, pop-ins) and not read yet, being read included: */
uint32_t ng_cpager_urgent(void);
/* all pages waiting, the margin's included */
uint32_t ng_cpager_waiting(void);
/* The next page to read: its number, where it goes, and its bytes in the
 * graphics (offset, length; the last page may be short). Urgent pages
 * first. 0 when there is none. */
int ng_cpager_take(uint32_t *page, uint8_t **dst, uint32_t *ofs, uint32_t *len);
/* a page taken is in its slot now; or it could not be read */
void ng_cpager_filled(uint32_t page);
void ng_cpager_failed(uint32_t page);
/* the hold given up (the card does not read): the urgent pages no longer
 * urgent (they pop in), ng_cpager_urgent() 0 */
void ng_cpager_unhold(void);

typedef struct
{
    uint32_t frames;        /* dry runs */
    uint32_t holds;         /* frames that held for a page */
    uint32_t popin_rows;    /* rows drawn transparent, their page not here */
    uint32_t popin_frames;  /* frames with a pop-in */
    uint32_t asked_must;    /* pages asked for: the picture's */
    uint32_t asked_ahead;   /* the margin's */
    uint32_t asked_popin;   /* pop-ins' */
    uint32_t read;          /* pages read */
    uint32_t failed;        /* pages that could not be read */
    uint32_t evicted;       /* slots given up */
    uint32_t dropped;       /* asks dropped, a queue full */
    uint32_t no_slot;       /* takes refused: every slot in use */
    uint32_t queue_max;     /* the most pages waiting */
    uint32_t used_pages;    /* distinct pages ever read */
} ng_cpager_stats_t;
const ng_cpager_stats_t *ng_cpager_stats(void);
/* pop-in rows in the frame drawn last (reset by ng_cpager_frame_begin()) */
uint32_t ng_cpager_frame_popins(void);

#ifdef __cplusplus
}
#endif

#endif
