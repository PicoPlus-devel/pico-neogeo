/*
 * ngoTool's picture picker: a game run from power on with the UniBIOS (the
 * AES, no buttons pressed, no sound), the frames of its attract mode shrunk
 * to the carousel's pictures, as tools/mkpictures.py makes the standard ones:
 * the 304x224 window the MVS's monitor shows (columns 8-311 of the 320)
 * shrunk to 128x96 by area averaging, RGB555.
 *
 * The emulator's core runs one game at a time: one ngt_run_attract() at a
 * time in the program.
 */
#ifndef NGT_PICKER_H
#define NGT_PICKER_H

#include <stddef.h>
#include <stdint.h>

#include "ngt_convert.h"
#include "ngt_job.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NGT_PIC_W 128
#define NGT_PIC_H 96
#define NGT_BIOS_SIZE 0x20000u

/* The frames tools/pictures.txt's pictures were chosen from: from 540 (after
 * the BIOS's logo), every 30th, to two minutes of the attract mode */
#define NGT_FIRST_FRAME 540
#define NGT_FRAME_STEP 30
#define NGT_LAST_FRAME 7200
#define NGT_FRAME_RATE 59.1856 /* frames a second */

/* The UniBIOS from a file: uni-bios.rom (128 KB) or a zip holding a 128 KB
 * .rom. malloc()ed; NULL: not. */
uint8_t *ngt_bios_file(const char *path);

/* The UniBIOS in folder dir, as the board looks for it (main.cpp
 * uniBiosFrom()): uni-bios.rom, else a zip whose name holds "bios" (shared:
 * "uni" and "bios", for the folder that other systems' BIOSes share).
 * from gets its path. NULL: none. */
uint8_t *ngt_bios_in(const char *dir, int shared, char *from, size_t fromlen);

/* The board's places on the card at root: /bios, then /roms/neogeo */
uint8_t *ngt_bios_on_card(const char *root, char *from, size_t fromlen);

/* copy (a whole .NGO, ngt_make_memory()'s) run with bios: frame(ctx, f, fb)
 * for each frame f from first, every step, to last (fb the 320x224 picture,
 * RGB555); frame returns non-zero to stop. 1: run; 0: the copy does not make
 * a cartridge. */
int ngt_run_attract(const uint8_t *copy, const uint8_t *bios, int first, int step, int last,
                    int (*frame)(void *ctx, int f, const uint16_t *fb), void *ctx);

/* fb (320x224) as the carousel's picture, NGT_PIC_W x NGT_PIC_H */
void ngt_shrink(const uint16_t *fb, uint16_t *pic);

/* The picture as a .555 file: the width and the height (uint16 each), then
 * the pixels, all little endian. out: 4 + 2 * NGT_PIC_W * NGT_PIC_H bytes. */
#define NGT_PIC_FILE (4 + 2 * NGT_PIC_W * NGT_PIC_H)
void ngt_pic_file(const uint16_t *pic, uint8_t *out);

/* updateAll's Neo Geo UniBIOS (pico-bootLoader updateAll.json,
 * bios_neogeo_unibios): the Universe BIOS 4.0 from its author's site,
 * uni-bios.rom in the zip */
#define NGT_UNIBIOS_URL "http://unibios.free.fr/download/uni-bios-40.zip"
#define NGT_UNIBIOS_SITE "unibios.free.fr"
#define NGT_UNIBIOS_CRC 0xa7aab458u

/* Downloads it and writes it as bios/uni-bios.rom on the card at root, where
 * picoNeoGeo takes it too. progress (may be NULL) as ngt_fetch()'s: non-zero
 * stops, also before the file is written. The BIOS (malloc'd,
 * NGT_BIOS_SIZE bytes), path the file written; NULL: not (err). */
uint8_t *ngt_bios_download(const char *root, int (*progress)(void *, uint64_t, uint64_t), void *ctx, char *path,
                           size_t pathlen, char *err, size_t errlen);

/* The UniBIOS for a game: on the card at root (ngt_bios_on_card(); root may
 * be NULL), else in the folder of the game's path, as the board's ROM
 * folder. NULL: none. */
uint8_t *ngt_find_bios(const char *root, const char *game_path, char *from, size_t fromlen);

/* g's picture pic onto the card at root (ngt_pictures_pick(): under its
 * names, and its clones' that show its picture before), recorded as picked.
 * Its lines to log. The files written; -1: failed (err). */
int ngt_picker_write(const char *root, const ngt_game_t *g, const uint16_t *pic, ngt_log_fn log, void *ctx, char *err,
                     size_t errlen);

#ifdef __cplusplus
}
#endif

#endif
