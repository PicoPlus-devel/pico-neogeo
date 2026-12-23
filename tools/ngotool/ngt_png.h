/*
 * PNG pictures for ngoTool: libretro-thumbnails' pictures of a game
 * (ngt_online.h) made pictures as the carousel and the pick window show
 * them.
 */
#ifndef NGT_PNG_H
#define NGT_PNG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NGT_PNG_MAX 4096 /* pixels a side, at most */

/* A PNG file's pixels: RGB, 8 bits each, its alpha (if any) laid over black.
 * Every colour type and bit depth, interlaced or not. malloc()ed; NULL: not
 * a PNG it takes (err). */
uint8_t *ngt_png_decode(const uint8_t *data, size_t len, int *w, int *h, char *err, size_t errlen);

/* The part sw x sh at (sx, sy) of rgb (w pixels wide, as ngt_png_decode()
 * gives it) shrunk or grown to dw x dh by area averaging in whole numbers,
 * into dst: RGB555 (0RRRRRGGGGGBBBBB), dstride pixels a row. */
void ngt_png_scale(const uint8_t *rgb, int w, int sx, int sy, int sw, int sh, uint16_t *dst, int dw, int dh,
                   int dstride);

/* A screen of the game (w x h) as an MVS monitor shows it, into dst (dw x dh,
 * RGB555): the 304 of its 320 columns (as much of a wider or narrower one; a
 * 304:224 one whole), the whole height. */
void ngt_png_screen(const uint8_t *rgb, int w, int h, uint16_t *dst, int dw, int dh);

/* A picture (w x h) whole inside dst (dw x dh, RGB555), as large as fits,
 * centred, the rest black. */
void ngt_png_fit(const uint8_t *rgb, int w, int h, uint16_t *dst, int dw, int dh);

#ifdef __cplusplus
}
#endif

#endif
