/*
 * ngoTool's picture picker: a game run from power on with the UniBIOS (the
 * AES, no buttons pressed, no sound), or a Neo Geo CD disc with a CD BIOS,
 * the frames of its attract mode shrunk to the carousel's pictures, as tools/mkpictures.py makes the standard ones:
 * the 304x224 window the MVS's monitor shows (columns 8-311 of the 320)
 * shrunk to 128x96 by area averaging, RGB555.
 *
 * The emulator's core runs one game at a time: one ngt_run_attract() or
 * ngt_run_disc() at a time in the program.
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

/* A frame (ngt_run_attract()'s fb) is NGT_FB_W x NGT_SHOWN_H; the screen
 * shows NGT_SHOWN_W of its columns from NGT_SHOWN_X on, which the picture is
 * made of */
#define NGT_FB_W 320
#define NGT_SHOWN_X 8
#define NGT_SHOWN_W 304
#define NGT_SHOWN_H 224
#define NGT_BIOS_SIZE 0x20000u

/* The frames tools/pictures.txt's pictures were chosen from: from 540 (after
 * the BIOS's logo), every 30th, to two minutes of the attract mode */
#define NGT_FIRST_FRAME 540
#define NGT_FRAME_STEP 30
#define NGT_LAST_FRAME 7200
#define NGT_LAST_DISC_FRAME 10650 /* a disc: three minutes, with its loads */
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

/* The same for the Neo Geo CD disc of the sheet cue, with the CD BIOS bios
 * (region USA, for English titles; a new backup memory). A disc that asks
 * something at its first start gets the button for it (disc_keys[]). 1: run;
 * 0: the disc cannot be read (why). */
int ngt_run_disc(const char *cue, const uint8_t *bios, int first, int step, int last,
                 int (*frame)(void *ctx, int f, const uint16_t *fb), void *ctx, char *why, size_t whylen);

/* fb (320x224) as the carousel's picture, NGT_PIC_W x NGT_PIC_H */
void ngt_shrink(const uint16_t *fb, uint16_t *pic);

/* The picture as a .555 file: the width and the height (uint16 each), then
 * the pixels, all little endian. out: 4 + 2 * NGT_PIC_W * NGT_PIC_H bytes. */
#define NGT_PIC_FILE (4 + 2 * NGT_PIC_W * NGT_PIC_H)
void ngt_pic_file(const uint16_t *pic, uint8_t *out);

/* The BIOS files picoNeoGeo needs on the card, as updateAll installs them
 * (pico-bootLoader updateAll.json, bios_neogeo_unibios, _sfix, _sm1 and
 * _unibioscd), to /bios:
 *   NGT_BIOS_UNI   uni-bios.rom, the Universe BIOS 4.0 (every game), in the
 *                  zip from its author's site
 *   NGT_BIOS_SFIX  sfix.sfix, the MVS's fix layer ROM (arcade mode)
 *   NGT_BIOS_SM1   sm1.sm1, the MVS's sound program (arcade mode)
 *   NGT_BIOS_CD    uni-bioscd.rom, the Universe BIOS CD 3.3 (Neo Geo CD
 *                  discs), in the zip from its author's site
 * The first three NGT_BIOS_SIZE bytes, the CD's NGT_BIOS_CD_SIZE. The
 * environment's NGT_UNIBIOS, NGT_SFIX, NGT_SM1 and NGT_UNIBIOSCD give other
 * addresses or files (tests). */
enum { NGT_BIOS_UNI, NGT_BIOS_SFIX, NGT_BIOS_SM1, NGT_BIOS_CD, NGT_BIOS_FILES };
#define NGT_UNIBIOS_SITE "unibios.free.fr"
#define NGT_BIOS_CD_SIZE 0x80000u

/* file i's name on the card, the site it is downloaded from, its size */
const char *ngt_bios_name(int i);
const char *ngt_bios_site(int i);
uint32_t ngt_bios_size(int i);

/* The files the card at root lacks, as bits 1 << i, where the board looks
 * for them (main.cpp loadUniBios(), mvsFile()): /bios, then /roms/neogeo;
 * the UniBIOS as ngt_bios_on_card(), sfix.sfix and sm1.sm1 loose or in MAME's
 * neogeo.zip. The CD's only when the card has /roms/neogeocd (discs), and
 * then any of the CD BIOSes the board takes (main.cpp cdBiosNames) in /bios
 * or /roms/neogeocd will do. */
int ngt_bios_missing(const char *root);

/* Downloads file i, checks its CRC and writes it to bios/<name> on the card
 * at root. progress (may be NULL) as ngt_fetch()'s: non-zero stops, also
 * before the file is written. The file (malloc'd, ngt_bios_size(i) bytes),
 * path the file written; NULL: not (err). */
uint8_t *ngt_bios_download(const char *root, int i, int (*progress)(void *, uint64_t, uint64_t), void *ctx,
                           char *path, size_t pathlen, char *err, size_t errlen);

/* The note on BIOS files that updateAll gives too */
#define NGT_BIOS_COPYRIGHT                                                                                         \
    "BIOS files are copyright of their manufacturers and are not part of this project. Holding the rights to "  \
    "them is your responsibility."

/* The UniBIOS for a game: on the card at root (ngt_bios_on_card(); root may
 * be NULL), else in the folder of the game's path, as the board's ROM
 * folder. NULL: none. */
uint8_t *ngt_find_bios(const char *root, const char *game_path, char *from, size_t fromlen);

/* A Neo Geo CD BIOS from a file: 512 KB, or a zip holding one under a name
 * the board takes. malloc()ed; NULL: not, or of no kind the core knows. */
uint8_t *ngt_cd_bios_file(const char *path);

/* The CD BIOS for a disc: on the card at root, as the board looks for it
 * (/bios, then /roms/neogeocd; root may be NULL), else in the folder where
 * the disc is (where: ngt_disc_t's) or the one above it. NULL: none. */
uint8_t *ngt_find_cd_bios(const char *root, const char *where, char *from, size_t fromlen);
/* in folder dir */
uint8_t *ngt_cd_bios_in(const char *dir, char *from, size_t fromlen);

/* g's picture pic of that kind (NGT_ONLINE_TITLE, _INGAME, _BOXART) onto the
 * card at root (ngt_pictures_pick(): under its names, and its clones' that
 * show its picture before), recorded as picked. Its lines to log. The files
 * written; -1: failed (err). */
int ngt_picker_write(const char *root, const ngt_game_t *g, int kind, const uint16_t *pic, ngt_log_fn log, void *ctx,
                     char *err, size_t errlen);
/* the same for the Neo Geo CD disc named disc */
int ngt_picker_write_disc(const char *root, const char *disc, int kind, const uint16_t *pic, ngt_log_fn log, void *ctx,
                          char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif
