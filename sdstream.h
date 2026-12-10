/*
 * The samples' blocks read from the card while a game runs (sdstream.c).
 */
#ifndef SDSTREAM_H
#define SDSTREAM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The places on the card of the samples: va_size bytes of the file at
 * `path` from byte va_ofs, then B's (vb_size, from vb_ofs); the offsets
 * multiples of NG_VBLK (the game's optimized copy, ngo.h). The card on SPI
 * `spi` (an spi_inst_t *) with chip select cs_pin. 0: they cannot be read
 * this way (no hardware SPI, clusters under 4 KB, too fragmented, no DMA
 * channels). FatFs's, before the reader runs. */
int sdstream_open(void *spi, unsigned cs_pin, const char *path, uint32_t va_ofs, uint32_t va_size, uint32_t vb_ofs,
                  uint32_t vb_size);

/* core1, often: a little of the reading (while it may) */
void sdstream_poll(void);

/* core0: the card the reader's (on) or FatFs's again (off: waits until the
 * reader lets it go) */
void sdstream_run(int on);
int sdstream_active(void);

typedef struct
{
    uint32_t blocks, sectors, commands, continued, errors, runs;
    uint32_t ccs, first_sector;           /* the card's addressing, the first run's start */
    uint32_t fail_state, fail_byte, fail_sector; /* the last failure: where, what the card said */
    uint32_t poll_us, poll_us_max; /* core1's time in sdstream_poll() */
    uint32_t nchk, chk[8][2];      /* NG_FRAME_STATS: the first blocks read and their sums */
} sdstream_stats_t;
const sdstream_stats_t *sdstream_stats(void);
#define SDSTREAM_CHECKS 8

#ifdef __cplusplus
}
#endif

#endif
