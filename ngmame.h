/*
 * A MAME set's files as the regions of the game's optimized copy (ngo.h):
 * the read callback of ngo_make() for MAME's zips, and for the same files
 * unpacked into a folder.
 *
 * The steps that load a set's files into the regions come from MAME's
 * software list (neogeo/ng_mame.h, by tools/mkneogeo.py); for a set the list
 * lacks, from the neogeo.xml entry its zip carries (homebrew comes with
 * one), or else from the files' usual names (.p1, .s1, .m1, .v1, .c1, ...).
 *
 * A file is looked for in the places given, in order: the set's own zip or
 * folder, then its parent's. In a zip by its CRC and size (MAME's names
 * change between versions, its CRCs do not), in a folder by its name, or
 * by its name without the extension and its size. Every file's CRC is
 * checked as it is read; a wrong one fails the copy.
 *
 * Zipped files are inflated as they are read, through a 32 KB window each,
 * up to NGM_STREAMS of them at once. ngo_make() reads the regions from
 * start to end, which reads each file from its start to its end as well.
 *
 * The regions come out as ngo_make() takes them: Darksoft's (the graphics'
 * bytes in its order), with the patches Darksoft's kof98 and mslugx carry.
 *
 * The same code runs on the board (FatFs) and on the PC (hosttest/ng_host).
 */
#ifndef NGMAME_H
#define NGMAME_H

#include <stdint.h>

#include "ngo.h"

#ifdef __cplusplus
extern "C" {
#endif

/* files at once (each with its own handle; inflated ones with 60 KB) */
#define NGM_STREAMS 4

/* The card, or the PC's disk. */
typedef struct
{
    void *ctx;
    /* path opened for reading: a handle >= 0, the file's size and its FAT
     * date << 16 | time; -1: no such file */
    int (*open)(void *ctx, const char *path, uint32_t *size, uint32_t *stamp);
    /* n bytes of the handle's file from byte ofs; 0: failed */
    int (*read)(void *ctx, int h, uint32_t ofs, void *buf, uint32_t n);
    void (*close)(void *ctx, int h);
    /* each() for every file in folder dir; 0: no such folder */
    int (*list)(void *ctx, const char *dir,
                void (*each)(void *arg, const char *name, uint32_t size, uint32_t stamp), void *arg);
    void *(*alloc)(uint32_t n); /* NULL: none */
    void (*free)(void *p);
} ngm_fs_t;

typedef struct ngm ngm_t;

/* A set's files, ready to be read. first and count: its steps in
 * ng_mame_steps (ng_games[].mame_first, mame_count), kind its enum
 * ng_mame_kind (NG_MAME_NONE, count 0: a set the table lacks). where: the
 * zips (*.zip) and folders to look in, in order. probe: only whether they
 * are all there, their sizes and names (the list of games), nothing to be
 * read. NULL when they are not all there or cannot be read; err then says
 * why. */
ngm_t *ngm_open(const ngm_fs_t *fs, int first, int count, int kind, const char *const *where, int nwhere, int probe,
                char *err, uint32_t errlen);

/* The regions' sizes (0: none) and the newest FAT stamp of their files,
 * as ngo_layout() takes them. */
void ngm_sizes(const ngm_t *m, uint32_t *size, uint32_t *stamp);

/* A merged zip's other sets: whether the zip m was opened from first holds
 * every file of the set at first, count (its steps in ng_mame_steps; files
 * by CRC and size) and at least one file m's own set does not use: a clone
 * of m's set in a merged zip. */
int ngm_holds(const ngm_t *m, int first, int count);

/* The set's name: MAME's, or its neogeo.xml's; "" when only the files'
 * names gave it. Its title, year and maker as its neogeo.xml has them
 * ("" when it has none). */
const char *ngm_name(const ngm_t *m);
const char *ngm_title(const ngm_t *m);
const char *ngm_year(const ngm_t *m);
const char *ngm_maker(const ngm_t *m);

/* ngo_io_t's read: ctx the ngm_t. 0: failed (ngm_error() says why). */
int ngm_read(void *ctx, int r, uint32_t ofs, void *buf, uint32_t n);

/* what went wrong, "" when nothing */
const char *ngm_error(const ngm_t *m);

/* How much the reading took: files inflated again from their start (a
 * window too few), bytes inflated in all. */
void ngm_counts(const ngm_t *m, uint32_t *restarts, uint32_t *inflated);

void ngm_close(ngm_t *m);

/* Darksoft's patches of a program as MAME's decrypted data has it, which a
 * .neo file holds (NeoSD's and Geolith's tools make them from MAME's
 * sets): the protection's check of KOF '98 (at 0xf6366) and Metal Slug X's
 * checks, which the core does not emulate (Metal Slug X stops at its
 * warning screen without them). Whether a set of the enum ng_mame_kind
 * kind needs them, and they applied to p, the program's first
 * NGM_PATCH_BYTES. A program patched already is left as it is. */
#define NGM_PATCH_BYTES 0x100000u
int ngm_patch_needed(int kind);
void ngm_patch_program(int kind, uint8_t *p);

#ifdef __cplusplus
}
#endif

#endif
