/*
 * ngoTool's standard pictures: the carousel pictures released with
 * pico-neogeo (NeoGeoMetadata.zip) installed on the SD card, from the newest
 * release or a zip the user has: the cartridges' (Metadata/neogeo/images/128/
 * <c>/<set>.555) and the Neo Geo CD discs' (Metadata/neogeocd/images/128/<c>/
 * <name of the disc's cue sheet>.555).
 *
 * Each of the card's two folders, /metadata/neogeo and /metadata/neogeocd,
 * keeps ngoTool's records of its set (the board reads only the pictures' own
 * paths); a set the zip does not hold is left as it is:
 *   release.txt    the release whose set is installed ("local": from a zip file)
 *   installed.txt  each standard file on the card and its CRC: the files the
 *                  next set may replace
 *   picked.txt     the pictures the user picked with ngoTool (one path a line)
 * A file that is neither the standard one nor recorded as such - picked, or
 * made by the user - is kept, unless the user asks to replace those too.
 * Each file is written through a temporary name, the records last.
 */
#ifndef NGT_PICTURES_H
#define NGT_PICTURES_H

#include <stddef.h>
#include <stdint.h>

#include "ngt_job.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NGT_PICTURES_ASSET "NeoGeoMetadata.zip"
#define NGT_RELEASES_URL "https://api.github.com/repos/PicoPlus-devel/pico-neogeo/releases"
#define NGT_LOCAL_TAG "local" /* release.txt of a set installed from a zip file */

typedef struct
{
    char tag[32];
    char asset[64]; /* its file's name */
    char url[1024];
    uint64_t size;
} ngt_release_t;

typedef struct
{
    int added, updated, current, kept, removed, left_out;
    int disc_files; /* of the zip's files, the discs' */
} ngt_pic_report_t;

/* What the card holds: the tag of its cartridges' set ("" none) and the
 * files the records of both sets list */
void ngt_pictures_card(const char *card, char *tag, size_t taglen, int *files);

/* url's body (or a file's, for tests), malloc'd with a 0 after it; progress
 * (may be NULL) gets the bytes so far and the whole (0: not known) and
 * returns non-zero to stop. 0: done; -1: not (err, *status as
 * ngt_http_get()). */
int ngt_fetch(const char *url, size_t limit, int timeout, int (*progress)(void *, uint64_t, uint64_t), void *ctx,
              uint8_t **data, size_t *len, int *status, char *err, size_t errlen);

/* path written whole through path.tmp; 0: done */
int ngt_write_whole(const char *path, const void *data, size_t len);

/* The newest release (vN.N or vN.N.N) that holds the set. 0: found; -1: not
 * (err). The environment's NGT_RELEASES and NGT_ASSET name another list and
 * asset, for tests (NGT_RELEASES may be a file). */
int ngt_pictures_latest(ngt_release_t *r, char *err, size_t errlen);

/* The set in zip[] onto the card; tag: its release, or NGT_LOCAL_TAG.
 * replace_mine: the user's pictures are replaced too. 0: done (rep); -1: not
 * (err), the card as it was or with some files of the set written. */
int ngt_pictures_install(const char *card, const uint8_t *zip, size_t len, const char *tag, int replace_mine,
                         ngt_pic_report_t *rep, ngt_log_fn log, void *ctx, char *err, size_t errlen);

/* The whole update, its lines to log: from zip_path when given, else from
 * the release rel (NULL: the newest is looked up) unless the card has its set
 * (force: every file checked anyway). progress(ctx, done, total) of the
 * download returns non-zero to stop. 1: installed; 0: the card has the set;
 * -1: failed (the reason logged). */
int ngt_pictures_update(const char *card, const char *zip_path, const ngt_release_t *rel, int force,
                        int replace_mine, int (*progress)(void *, uint64_t, uint64_t), void *pctx, ngt_log_fn log,
                        void *ctx);

/* The picture file the card has for the game name (Metadata/neogeo/images/128/<c>/
 * <name>.555), malloc()ed, len bytes; NULL: none */
uint8_t *ngt_pictures_get(const char *card, const char *name, size_t *len);

/* A picture the user picked (file: a .555, len bytes) onto the card: under
 * names[0 .. own-1] (the game's), and under names[own .. n-1] (its clones')
 * where a clone has no picture or the one names[0] had; each recorded in
 * picked.txt, so that the standard set keeps it. Its lines to log. The files
 * written; -1: failed (err). */
int ngt_pictures_pick(const char *card, char (*names)[16], int n, int own, const uint8_t *file, size_t len,
                      ngt_log_fn log, void *ctx, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif
