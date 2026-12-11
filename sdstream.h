/*
 * The samples' blocks and the sprites' graphics pages read from the card
 * while a game runs (sdstream.c).
 */
#ifndef SDSTREAM_H
#define SDSTREAM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The places on the card of the samples: va_size bytes of the file at
 * `path` from byte va_ofs, then B's (vb_size, from vb_ofs); and of the
 * graphics (c_size bytes from byte c_ofs), from their byte c_first on (0 or
 * c_first >= c_size: none); the offsets and c_first multiples of NG_VBLK
 * (the game's optimized copy, ngo.h). The card on SPI `spi` (an
 * spi_inst_t *) with chip select cs_pin. 0: they cannot be read this way (no
 * hardware SPI, clusters under 4 KB, too fragmented, no DMA channels).
 * FatFs's, before the reader runs. */
int sdstream_open(void *spi, unsigned cs_pin, const char *path, uint32_t va_ofs, uint32_t va_size, uint32_t vb_ofs,
                  uint32_t vb_size, uint32_t c_ofs, uint32_t c_first, uint32_t c_size);

/* core1, often: a little of the reading (while it may) */
void sdstream_poll(void);

/* core0: the card the reader's (on) or FatFs's again (off: waits until the
 * reader lets it go) */
void sdstream_run(int on);
int sdstream_active(void);

/* core0: the graphics' bytes ofs .. ofs + len - 1 (multiples of 512, from
 * c_first, within one NG_VBLK of them) into dst (PSRAM, the cached alias;
 * written past the cache, its lines dropped when done), read when no sample
 * block waits; given back with `tag` by sdstream_c_done(), in order. 0: not
 * taken (the queue full, out of range). */
int sdstream_c_post(uint32_t tag, uint8_t *dst, uint32_t ofs, uint32_t len);
/* core0: the next job done: its tag and whether it was read; 0 when none */
int sdstream_c_done(uint32_t *tag, int *ok);
/* core0: jobs posted and not taken back */
uint32_t sdstream_c_pending(void);
/* core0, while it waits for graphics' pages: the reader worked from here
 * too (the graphics' jobs only), so a page is read whatever core1 is
 * doing. */
void sdstream_assist(void);
void sdstream_stats_reset_max(void); /* NG_FRAME_STATS: a window's maxima start again */

typedef struct
{
    uint32_t blocks, sectors, commands, continued, errors, runs;
    uint32_t cpages; /* the graphics' jobs read */
    uint32_t ccs, first_sector;           /* the card's addressing, the first run's start */
    uint32_t fail_state, fail_byte, fail_sector; /* the last failure: where, what the card said */
    uint32_t poll_us, poll_us_max; /* core1's time in sdstream_poll() */
    uint32_t nchk, chk[8][2];      /* NG_FRAME_STATS: the first blocks read and their sums */
    /* NG_FRAME_STATS: the graphics' jobs timed (posted -> started -> read),
     * the card's answer to a command (command -> first sector's token), and
     * the longest gap between core1's polls while a read runs; the _max
     * ones until sdstream_stats_reset_max() */
    uint32_t cjobs, cwait_us, cwait_max, crun_us, crun_max, cacc_n, cacc_us, cacc_max, gap_max;
    /* the wait split: behind other reads (the reader busy since the post),
     * then until core1 looked (the reader idle) */
    uint32_t cqueue_us, cnotice_us, cnotice_max;
} sdstream_stats_t;
const sdstream_stats_t *sdstream_stats(void);
#define SDSTREAM_CHECKS 8

#ifdef __cplusplus
}
#endif

#endif
