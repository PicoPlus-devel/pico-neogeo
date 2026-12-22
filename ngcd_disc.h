/*
 * The Neo Geo CD's disc for the core (ng.h's ng_cd_disc_t): a .cue sheet and
 * its track files (.bin with 2352-byte sectors, .iso with 2048, .wav),
 * read through the platform's file functions - stdio on the host, FatFs on
 * the board.
 *
 * The tracks' places on the disc are as pico-pcePlus and pico-genesisPlus
 * work them out (Redump's file per track, one file for all tracks, INDEX 00
 * pregaps inside a file, PREGAP directives): a track's LBA is its INDEX 01,
 * the first track's pregap not counted (MSF = LBA + 150).
 */
#ifndef NGCD_DISC_H
#define NGCD_DISC_H

#include <stdint.h>

#include "neogeo/ng.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
    void *(*open)(const char *path);           /* NULL: cannot */
    uint64_t (*size)(void *f);
    /* len bytes at off; returns the bytes read */
    uint32_t (*read_at)(void *f, uint64_t off, void *dst, uint32_t len);
    void (*close)(void *f);
    void *(*alloc)(uint32_t bytes); /* the disc's tables (PSRAM on a board) */
    void (*free)(void *p);
} ngcd_io_t;

/* 0: not a disc it can read (the reason printed). The disc stays open
 * until ngcd_disc_close(). */
int ngcd_disc_open(const char *cue_path, const ngcd_io_t *io);
void ngcd_disc_close(void);
/* the open disc, for ng_cd_t.disc (NULL: none) */
const ng_cd_disc_t *ngcd_disc(void);
/* what was read since the last call (the host's load times) */
uint32_t ngcd_disc_data_sectors(void);
/* the file a track is in, and where in it the track starts (bytes); 0: no
 * such track */
int ngcd_disc_track_file(unsigned track, char *path, uint32_t n, uint64_t *offset);
void ngcd_disc_print(void);

#ifdef __cplusplus
}
#endif

#endif
