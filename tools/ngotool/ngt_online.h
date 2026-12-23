/*
 * Online pictures for the pick window: a game's title screen, a picture of
 * it being played and its box art from libretro-thumbnails
 * (github.com/libretro-thumbnails, "SNK - Neo Geo"), free and without an
 * account, at the commit ngt_online_names.h (tools/mkonline.py) was made
 * from.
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

/* The pictures libretro-thumbnails has of set (a clone without its own: its
 * parent's): bit k for kind k; 0: none. */
unsigned ngt_online_kinds(const char *set);

/* Kind k's picture of set, fetched: pic (NGT_PIC_W x NGT_PIC_H) as the
 * carousel shows it, shown (NGT_SHOWN_W x NGT_SHOWN_H) as the pick window
 * shows it large, RGB555. A title screen or in-game picture: the 304 columns
 * an MVS monitor shows, the whole height; box art: whole, as large as fits,
 * the rest black. progress (may be NULL) as ngt_fetch()'s, returning
 * non-zero to stop. 0: done; 1: libretro-thumbnails does not have it; -1:
 * not (err). The environment's NGT_LIBRETRO names another place to fetch
 * from, for tests: a folder holding Named_Titles, Named_Snaps and
 * Named_Boxarts. */
int ngt_online_get(const char *set, int kind, uint16_t *pic, uint16_t *shown,
                   int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif
