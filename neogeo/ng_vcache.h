/*
 * The samples (the V ROMs) of a game whose samples do not all fit in memory:
 * a cache of 4 KB blocks, filled from the card while the game runs.
 *
 * The samples are only read by the YM2610's synthesis (ng_fm.c), which runs
 * a frame behind the machine (on the board on core1, from the register log
 * of each frame). Before a frame's sound is made, its log is looked at
 * (ng_vcache_scan()): the blocks its ADPCM key-ons start with are asked for
 * then, the first of each first. A sample that plays on asks for the blocks
 * ahead of it as it enters each one (ng_vcache_enter()). A block not here
 * when it is played plays as silence (a miss, counted).
 *
 * The blocks of the samples are numbered over A's, then B's (when the game
 * has a separate B ROM). The machine never reads the samples (ng_ym.c's
 * flags come from the addresses), so the cache changes the sound only.
 *
 * Everything here runs on one core (the synthesis's), the reader included
 * (ng_vcache_take() .. ng_vcache_filled()); ng_vcache_init() is called
 * while that core does none of it.
 */
#ifndef NG_VCACHE_H
#define NG_VCACHE_H

#include <stdint.h>

#include "ng.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NG_VBLK_SHIFT 12
#define NG_VBLK (1u << NG_VBLK_SHIFT)

/* the bytes ng_vcache_init() needs for its tables */
uint32_t ng_vcache_table_bytes(uint32_t va_size, uint32_t vb_size, uint32_t slots);

/* The cache for samples A of va_size bytes and B of vb_size (0: B reads A's
 * samples), sizes multiples of NG_VBLK: mem holds `slots` blocks, the first
 * `preloaded` blocks (A's, then B's) in slots 0 .. preloaded - 1 already;
 * tables of ng_vcache_table_bytes(). mem NULL: off. */
void ng_vcache_init(uint32_t va_size, uint32_t vb_size, uint8_t *mem, uint32_t slots, uint32_t preloaded,
                    void *tables);
int ng_vcache_on(void);

/* The synthesis. A frame's log, before its sound is made: the blocks its
 * key-ons start with asked for. */
void ng_vcache_scan(const ng_ym_log_t *log);

/* User (0-5 ADPCM-A's channels, 6 ADPCM-B) plays block b of region (0 A, 1
 * B), its sample ending in block end_b: the block's bytes (valid while the
 * user is in it), or NULL when it is not here (asked for first). The blocks
 * after it are asked for. */
const uint8_t *ng_vcache_enter(int user, int region, uint32_t b, uint32_t end_b);

/* The reader, one block at a time. The blocks waiting to be read: */
extern uint32_t ng_vcache_waiting;
/* the next block asked for (its number), or -1 */
int32_t ng_vcache_next(void);
/* the next block asked for and where it goes (a slot given up for it): 0 when
 * there is none */
int ng_vcache_take(uint32_t *block, uint8_t **dst);
/* the block taken is in its slot now; or it could not be read */
void ng_vcache_filled(uint32_t block);
void ng_vcache_failed(uint32_t block);
/* block's place: region (0 A, 1 B) and the block within it */
static inline void ng_vcache_where(uint32_t block, uint32_t va_blocks, int *region, uint32_t *b)
{
    *region = block >= va_blocks;
    *b = block - (block >= va_blocks ? va_blocks : 0);
}
uint32_t ng_vcache_va_blocks(void);

typedef struct
{
    uint32_t misses;    /* bytes played as silence, their block not here */
    uint32_t miss_runs; /* blocks entered and not here */
    uint32_t asked;     /* blocks asked for */
    uint32_t read;      /* blocks read */
    uint32_t failed;    /* blocks that could not be read */
    uint32_t dropped;   /* asks dropped, the queue full */
    uint32_t queue_max; /* the most blocks waiting */
} ng_vcache_stats_t;
const ng_vcache_stats_t *ng_vcache_stats(void);

#ifdef __cplusplus
}
#endif

#endif
