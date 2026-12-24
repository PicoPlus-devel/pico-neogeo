/*
 * Online pictures, for the pick window and for all the games of a card at
 * once (ngt_pictures_online()): a game's title screen, a picture of it being
 * played and its box art from libretro-thumbnails
 * (github.com/libretro-thumbnails, "SNK - Neo Geo" and "SNK - Neo Geo CD"),
 * free and without an account, at the commits ngt_online_names.h
 * (tools/mkonline.py) was made from.
 */
#ifndef NGT_ONLINE_H
#define NGT_ONLINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
    NGT_ONLINE_TITLE,  /* the title screen (Named_Titles) */
    NGT_ONLINE_INGAME, /* the game being played (Named_Snaps) */
    NGT_ONLINE_BOXART, /* the box art (Named_Boxarts) */
    NGT_ONLINE_KINDS
};

/* "Title screen", "In-game", "Box art" */
extern const char *const ngt_online_kind_names[NGT_ONLINE_KINDS];
/* "title", "ingame", "boxart": on the command line and in online.txt */
extern const char *const ngt_online_kind_keys[NGT_ONLINE_KINDS];
/* "title screen", "in-game picture", "box art": in the log */
extern const char *const ngt_online_kind_words[NGT_ONLINE_KINDS];
/* "title screens", "in-game pictures", "box art" */
extern const char *const ngt_online_kind_plural[NGT_ONLINE_KINDS];

/* The pictures libretro-thumbnails has of set (a clone without its own: its
 * parent's): bit k for kind k; 0: none. */
unsigned ngt_online_kinds(const char *set);

/* Kind k's picture of set, fetched: pic (NGT_PIC_W x NGT_PIC_H) as the
 * carousel shows it, shown (NGT_SHOWN_W x NGT_SHOWN_H; may be NULL) as the pick window
 * shows it large, RGB555. A title screen or in-game picture: the 304 columns
 * an MVS monitor shows, the whole height; box art: whole, as large as fits,
 * the rest black. progress (may be NULL) as ngt_fetch()'s, returning
 * non-zero to stop. 0: done; 1: libretro-thumbnails does not have it; -1:
 * not (err). The environment's NGT_LIBRETRO names another place to fetch
 * from, for tests: a folder holding Named_Titles, Named_Snaps and
 * Named_Boxarts. */
int ngt_online_get(const char *set, int kind, uint16_t *pic, uint16_t *shown,
                   int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen);

/* The name of set's kind picture there (a clone without its own: its
 * parent's); NULL: none */
const char *ngt_online_name(const char *set, int kind);

/* The Neo Geo CD: the name libretro-thumbnails gives kind's picture of the
 * disc named disc (its .cue sheet's name, each of &*\/:`<>?|" taken as _):
 * that name (else that name, case ignored), else one of the same title (to
 * its first " ("), case ignored, whose region (its first brackets) is the
 * disc's, else the first of World, USA, Export, Europe and Japan it holds;
 * of equals the first; else the name tools/online_names.txt gives the disc.
 * NULL: none. */
const char *ngt_online_disc(const char *disc, int kind);

/* As ngt_online_get(), kind's picture of the disc (ngt_online_disc()). The
 * environment's NGT_LIBRETRO_CD names another place to fetch from, for
 * tests. */
int ngt_online_get_disc(const char *disc, int kind, uint16_t *pic, uint16_t *shown,
                        int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif
