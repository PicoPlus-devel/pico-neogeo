/*
 * ngoTool's Neo Geo CD discs: found in a folder of discs as picoNeoGeo takes
 * them (main.cpp scanDiscs(), ngcd_disc.c), and copied to the card as they
 * are. A disc is a .cue sheet and the track files it names: in a folder of
 * its own, loose in the folder of discs, or in a zip (Redump's form), which
 * is unpacked while it is copied. Nothing is converted: the board plays the
 * sheet and its tracks.
 *
 * A disc goes to <dest>/<sheet>/, where <sheet> is its sheet's name without
 * .cue and <dest> is the card's /roms/neogeocd or a folder of the user's.
 * The board takes the folder's name as the disc's title, and the sheet's
 * name for its save and its carousel picture.
 *
 * Shared by ngoTool.exe and its host test build; py/ngotool/discs.py is the
 * same in Python.
 */
#ifndef NGT_DISCS_H
#define NGT_DISCS_H

#include <stddef.h>
#include <stdint.h>

#include "ngt_job.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where a disc is; of a sheet found twice the lower one is taken */
enum ngt_disc_form
{
    NGT_DISC_FOLDER, /* a sheet in a folder of its own */
    NGT_DISC_CUE,    /* a sheet loose in the folder of discs */
    NGT_DISC_ZIP,    /* a sheet in a zip */
    NGT_DISC_FORMS
};
extern const char *const ngt_disc_form_name[NGT_DISC_FORMS];

#define NGT_MAX_DISCS 256  /* the board lists this many (main.cpp MAX_DISCS) */
#define NGT_CUE_MAX 65536  /* the board reads a sheet up to this size (ngcd_disc.c) */
#define NGT_DISC_TRACKS 99 /* and this many tracks */

typedef struct
{
    char name[256];       /* the sheet's name without .cue: its folder in dest */
    char from[256];       /* where it was found, for the log: the folder's, the sheet's or the zip's name */
    char where[NGT_PATH]; /* the folder the sheet is in, or the zip */
    int form;             /* enum ngt_disc_form */
    int nfiles;           /* the sheet and the files it names */
    char **file;          /* each one's name in where (in a zip its path there), file[0] the sheet */
    uint64_t *size;
    uint64_t total;
    char problem[256]; /* why the board cannot play it, "" none: it is left out */
} ngt_disc_t;

typedef struct
{
    ngt_disc_t *d;
    int n, cap;
} ngt_disc_list_t;

/* src's discs added to list, which stays sorted by name: src a disc (a .cue
 * sheet, a zip) or a folder of them, whose folders are looked into one level
 * deep. log (may be NULL) gets a line for each entry that looks like a disc
 * but is none (a zip or folder of tracks without a sheet, a CHD image). 0:
 * src cannot be read. */
int ngt_disc_scan(const char *src, ngt_disc_list_t *list, ngt_log_fn log, void *ctx);
void ngt_disc_list_free(ngt_disc_list_t *list);

/* Where the discs go: the card's /roms/neogeocd (card the root), or folder */
void ngt_disc_dest(char *out, size_t n, const char *card, const char *folder);

/* What d's copy in dest is: NGT_MISSING (no folder of it), NGT_OLD (its
 * folder lacks a file, or one of another size), NGT_CURRENT, or NGT_LEFT_OUT
 * (d has a problem). */
int ngt_disc_state(const char *dest, const ngt_disc_t *d);

/* What d's copy in dest takes of the disk (ngt_job.h) */
int64_t ngt_disc_room(const char *dest, const ngt_disc_t *d, const ngt_disk_t *k);

/* Copies d into dest/<name>/: its tracks first, its sheet last, so that the
 * board never lists a disc whose copy is not whole. progress (may be NULL)
 * gets the bytes done and returns non-zero to stop. Its lines for the log.
 * 1: copied, 0: failed, -1: stopped. */
int ngt_disc_copy(const char *dest, const ngt_disc_t *d, int (*progress)(void *ctx, uint64_t done, uint64_t total),
                  void *pctx, ngt_log_fn log, void *ctx);

/* d's own copy, for a use of it that outlives its list. 0: out of memory */
int ngt_disc_dup(ngt_disc_t *out, const ngt_disc_t *d);
void ngt_disc_free(ngt_disc_t *d);

/* A sheet of d that can be played from where it is, its path in cue: d's
 * own, for a zip its copy in dest (may be NULL) when that is current, else
 * the zip unpacked to a folder for temporary files, whose path temp gets
 * ("" otherwise); ngt_disc_close() removes that. progress as
 * ngt_disc_copy()'s. 1: done, 0: failed (err), -1: stopped. */
int ngt_disc_open(const char *dest, const ngt_disc_t *d, char *cue, size_t cuelen, char *temp, size_t templen,
                  int (*progress)(void *ctx, uint64_t done, uint64_t total), void *pctx, char *err, size_t errlen);
void ngt_disc_close(const ngt_disc_t *d, const char *temp);

/* The discs in dest (the card's /roms/neogeocd): a line for the log when the
 * board has no room for all of them in its list, after the games of the
 * /roms/neogeo beside it, else "" */
void ngt_disc_count(const char *dest, char *note, size_t n);

/* The first line of a copy */
void ngt_disc_banner(const char *dest, char *line, size_t n);

#ifdef __cplusplus
}
#endif

#endif
