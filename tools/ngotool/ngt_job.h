/*
 * ngoTool's work, the same in its command line and its window: the games of
 * the sources the user gives, where their copies go, which of them to make,
 * and making one.
 */
#ifndef NGT_JOB_H
#define NGT_JOB_H

#include <stddef.h>
#include <stdint.h>

#include "ngt_convert.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef NGT_VERSION
#define NGT_VERSION "dev"
#endif

typedef void (*ngt_log_fn)(void *ctx, const char *line);

/* The games of src[]: each a game (a Darksoft or MAME folder, a .neo file,
 * a zip) or a folder of games. A set found twice is taken once: from a
 * source before a copy, else in the lower form. log gets a line for each
 * source and entry that is not a game. */
void ngt_gather(const char *const *src, int nsrc, ngt_list_t *list, ngt_log_fn log, void *ctx);

/* Where the copies go */
typedef struct
{
    char dir[NGT_PATH]; /* the folder that gets <set>/<set>.NGO */
    int card;           /* dir is a card's /roms/neogeo */
    ngt_list_t on_card; /* the card's games, each entry (a set may be there twice) */
} ngt_dest_t;

/* card: the card's root, else folder. make: dir is made when it is not
 * there. 0: done; -1: dir is a file, or cannot be made. */
int ngt_dest_open(ngt_dest_t *d, const char *card, const char *folder, int make);
void ngt_dest_close(ngt_dest_t *d);
/* g's copy in d */
void ngt_dest_copy(const ngt_dest_t *d, const ngt_game_t *g, char *out, size_t n);

enum ngt_state
{
    NGT_MISSING,  /* no copy yet */
    NGT_OLD,      /* a copy that is not current (its source changed, or it is damaged) */
    NGT_CURRENT,  /* a current copy */
    NGT_LEFT_OUT, /* the card's folder of the set holds its files: the board makes its copy there itself */
    NGT_ONLY_COPY /* the source is only a copy: nothing to make it from */
};
extern const char *const ngt_state_name[];

/* What g's copy in d is. note (may be NULL) gets a line for the log, or "". */
int ngt_dest_state(const ngt_dest_t *d, const ngt_game_t *g, char *note, size_t n);

/* Room on the disk. Each file is counted in whole clusters, with the folders
 * made for it and less what it replaces. */
typedef struct
{
    uint64_t free; /* UINT64_MAX: not known */
    uint32_t cluster;
} ngt_disk_t;

/* path's disk; path need not be there yet */
void ngt_disk(const char *path, ngt_disk_t *k);
/* what a file of size bytes takes of it */
int64_t ngt_on_disk(const ngt_disk_t *k, uint64_t size);
/* what g's copy in d takes (less than 0: it is smaller than the one there) */
int64_t ngt_game_room(const ngt_dest_t *d, const ngt_game_t *g, const ngt_disk_t *k);

/* Files written one after another: the most they take together at any time */
typedef struct
{
    int64_t now, most;
    int n;
} ngt_need_t;

void ngt_need_add(ngt_need_t *s, int64_t room);
/* what they need free, with something to spare (the folders' own lists, a BIOS file) */
uint64_t ngt_need_total(const ngt_need_t *s, const ngt_disk_t *k);
/* 1: k has room for them, or that is not known; 0: not, and line says so.
 * what: "game", "disc" */
int ngt_enough(const ngt_need_t *s, const ngt_disk_t *k, const char *what, char *line, size_t n);

/* Makes g's copy in d: its folder, the copy, and its lines for the log
 * ("made from ...", "failed: ...", and a warning when it lies in many pieces
 * on the disk). progress as ngt_make() takes it. 1: made, 0: failed, -1:
 * stopped. */
int ngt_make_copy(const ngt_dest_t *d, const ngt_game_t *g, int (*progress)(void *ctx, uint32_t done, uint32_t total),
                  void *pctx, ngt_log_fn log, void *ctx);

/* The games the board lists from d (a card): a line for the log when that
 * is more than it shows, else "" */
void ngt_dest_count(const ngt_dest_t *d, char *note, size_t n);

/* The first line of a conversion */
void ngt_banner(const ngt_dest_t *d, char *line, size_t n);

/* A copy in more pieces than this on its disk gets a warning: the board may
 * not read it while the game plays (sdstream.c MAX_RUNS is 48, for V-A, V-B
 * and the paged graphics together) */
#define NGT_MAX_PIECES 32

#ifdef __cplusplus
}
#endif

#endif
