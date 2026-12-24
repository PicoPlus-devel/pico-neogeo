/*
 * ngoTool's converter: the games in a folder of ROMs, found as the board
 * finds them on its card (main.cpp's scan), and each made into its optimized
 * copy (ngo.h) on the PC. The copy's data is the board's, byte for byte: the
 * same ngo_make() reads the same regions.
 *
 * The forms, as the board takes them: Darksoft's folders (also MiSTer's,
 * with romset.xml or romsets.xml for V-B in vroma0, and prom1 for the SMA and
 * PVC games), NeoSD/Geolith .neo files, MAME's zips and unpacked folders
 * (ngmame.h: split, merged and non-merged; homebrew by its neogeo.xml or its
 * zip's name), and a folder that holds only a copy.
 *
 * The copies ngoTool writes are "card-ready": /roms/neogeo/<set>/<set>.NGO,
 * no source beside it. The board lists such a folder before a .neo file or
 * zip of the same set and checks only its sizes (main.cpp probeNgo(),
 * ngoCurrent()), so the stamps in its header are the PC's, for ngoTool's own
 * check whether a copy is current.
 *
 * Shared by ngoTool.exe, its host test build and hosttest/ng_host
 * (--make-ngo).
 */
#ifndef NGT_CONVERT_H
#define NGT_CONVERT_H

#include <stddef.h>
#include <stdint.h>

#include "ngo.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where a game's data is; of a set found twice the lower one is taken, as
 * the board does (main.cpp GameSrc). */
enum ngt_form
{
    NGT_DARKSOFT, /* a folder of Darksoft's files, or only the copy */
    NGT_MAMEDIR,  /* a folder of MAME's files */
    NGT_NEO,      /* a .neo file */
    NGT_ZIP,      /* a MAME zip: its own, or for a merged set's clone its parent's */
    NGT_FORMS
};
extern const char *const ngt_form_name[NGT_FORMS];

#define NGT_PATH 1024
#define NGT_MAX_GAMES 512 /* the board lists this many, discs included (nglist.h NGL_MAX_GAMES) */

typedef struct
{
    char set[16];        /* the copy's name: MAME's when the table knows the set, else the source's */
    char name[80];       /* the entry in its folder: the folder's, the .neo's or the zip's name */
    char path[NGT_PATH]; /* that folder or file */
    int id;              /* ng_games[], -1: a set the table does not know */
    int form;            /* enum ngt_form */
    int copy_only;       /* a folder with only the copy (NGT_DARKSOFT) */
    char title[64];      /* MAME's (to its first " / "), else its neogeo.xml's, romset.xml's or .neo's */
    char year[8], maker[48];
    uint32_t size[NGO_REGIONS], stamp[NGO_REGIONS]; /* the regions, as the copy's header has them */
    uint32_t vb_split;            /* Darksoft: V-B from here in vroma0, 0: none */
    uint32_t p1_ofs;              /* Darksoft: the program from here in prom1, 0: none */
    uint32_t neo_ofs[NGO_REGIONS]; /* .neo: the regions in the file */
    int patch_kind;               /* .neo: its program patched (ngm_patch_program()), 0: not */
    char where[4][NGT_PATH];      /* MAME: its zip or folder, its parent's, more given ("": none) */
} ngt_game_t;

/* Choices for one entry (hosttest/ng_host's --mame-set, --mame-parent) */
typedef struct
{
    const char *set;          /* MAME: the set to take from the zip or folder (a clone in a merged zip), NULL: its own */
    const char *const *extra; /* MAME: more zips or folders to look for its files in */
    int nextra;
} ngt_opts_t;

/* The games of path, one entry of a folder of ROMs: a folder, a .neo file or
 * a zip (a merged zip may hold clones too). Up to max into g; the number.
 * 0: none, and err says why ("" for an entry that is no game at all, such as
 * neogeo.zip or a text file). o may be NULL. */
int ngt_probe(const char *path, const ngt_opts_t *o, ngt_game_t *g, int max, char *err, size_t errlen);

/* Makes g's copy at out (its folder must be there): the file's clusters
 * taken first, the header written last. h gets the header. NULL when done,
 * else what went wrong (why, or a short text; NGT_STOPPED when progress
 * stopped it). progress (may be NULL) returns non-zero to stop: the copy is
 * then removed. */
const char *ngt_make(const ngt_game_t *g, const char *out, int (*progress)(void *ctx, uint32_t done, uint32_t total),
                     void *ctx, ngo_header_t *h, char *why, size_t whylen);
extern const char NGT_STOPPED[];

/* g's copy made in memory (for the picture picker; a copy-only folder's copy
 * read and its data CRC checked): malloc()ed, h->total bytes, h its header.
 * NULL: failed, why says why (NGT_STOPPED's text when progress stopped it). */
uint8_t *ngt_make_memory(const ngt_game_t *g, int (*progress)(void *ctx, uint32_t done, uint32_t total), void *ctx,
                         ngo_header_t *h, char *why, size_t whylen);

/* 1: the file at path has a whole header (ngo_check()) of at least its size,
 * into h */
int ngt_read_header(const char *path, ngo_header_t *h);

/* 1: out is g's copy and current: whole, of g's set, the same sizes and
 * stamps */
int ngt_current(const ngt_game_t *g, const char *out);

/* The romset.xml for the folder of g's copy, when the table does not know
 * the set and its source gives a title: picoNeoGeo takes the title, maker
 * and year of a folder with only the copy from it. 0: none wanted. */
int ngt_names_xml(const ngt_game_t *g, char *xml, size_t n);

/* The table's game of a set or of Darksoft's name for its folder, -1: none */
int ngt_find_set(const char *name);

/* MAME's machine of a set (ng_games.h ng_machine_names[]), NULL: not in the
 * table */
const char *ngt_machine(const char *set);

/* The names a game's picture goes under: set, MAME's name of game id
 * (ng_games[], -1: none) and the Darksoft folders' names of it (*own of
 * them); with clones, its clones' after those. Up to max into names; the
 * number. */
int ngt_picture_names(int id, const char *set, int clones, char (*names)[16], int max, int *own);

/* A list of games. */
typedef struct
{
    ngt_game_t *g;
    int n, cap;
} ngt_list_t;

/* root's entries probed, their games added to list; a set the list has
 * already is kept in the lower form (all: added again). log (may be NULL)
 * gets a line for each entry that is not a game and says why. 0: root
 * cannot be read. */
int ngt_scan(const char *root, ngt_list_t *list, int all, void (*log)(void *ctx, const char *line), void *ctx);
void ngt_list_free(ngt_list_t *list);

/* path joined with name, with the system's separator */
void ngt_join(char *out, size_t n, const char *path, const char *name);

#ifdef __cplusplus
}
#endif

#endif
