/*
 * The game's optimized copy on the card (ngo.c): one file, <SET>.NGO in the
 * game's folder, made once from its Darksoft files.
 *
 * A 4 KB header, then the regions in the order below, each from a 4 KB
 * boundary (padded with zeros), in the form the machine takes them: the
 * sprites' graphics and the fix layer packed for the drawing (ng_c_pack(),
 * ng_s_pack()), the rest as Darksoft gives them. The header is written last:
 * a file without a whole one is made again.
 *
 * The same code makes the file on the board (main.cpp, FatFs) and on the PC
 * (hosttest/ng_host --make-ngo), byte for byte the same data.
 */
#ifndef NGO_H
#define NGO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum
{
    NGO_P,  /* the 68000's program (prom) */
    NGO_M1, /* the Z80's (m1rom) */
    NGO_S,  /* the fix layer (srom), packed */
    NGO_C,  /* the sprites' graphics (crom0), packed */
    NGO_VA, /* ADPCM-A samples (vroma0) */
    NGO_VB, /* ADPCM-B samples (vromb0, most games: none) */
    NGO_REGIONS
};

#define NGO_MAGIC 0x314f474eu /* "NGO1" */
#define NGO_LAYOUT 1u          /* the regions' form; a change makes every file again */
#define NGO_HEADER 4096u       /* the header's sector(s), the data after them */
#define NGO_ALIGN 4096u        /* each region from such a boundary */

/* the Darksoft files the regions come from */
extern const char *const ngo_source[NGO_REGIONS];

typedef struct
{
    uint32_t magic, layout;
    char set[16];                       /* the MAME set's name */
    uint32_t ofs[NGO_REGIONS];          /* in the file */
    uint32_t size[NGO_REGIONS];         /* 0: none */
    uint32_t src_stamp[NGO_REGIONS];    /* the Darksoft files' FAT date << 16 | time */
    uint32_t total;                     /* the file's bytes */
    uint32_t data_crc;                  /* CRC-32 of the bytes after the header */
    uint32_t header_crc;                /* CRC-32 of the fields above */
} ngo_header_t;

/* The places of regions of these sizes (size[r] 0: none), the header's
 * fields but the CRCs. */
void ngo_layout(ngo_header_t *h, const char *set, const uint32_t *size, const uint32_t *stamp);

/* 1: a whole header of this layout (magic, layout, its CRC, sizes that add
 * up) */
int ngo_check(const ngo_header_t *h);

/* 1: made from files of these sizes and stamps (stamp NULL: sizes only) */
int ngo_same_source(const ngo_header_t *h, const uint32_t *size, const uint32_t *stamp);

/* The making's input and output. */
typedef struct
{
    void *ctx;
    /* n bytes of region r's Darksoft file from byte ofs; 0: failed */
    int (*read)(void *ctx, int r, uint32_t ofs, void *buf, uint32_t n);
    /* n bytes into the file at byte ofs; 0: failed */
    int (*write)(void *ctx, uint32_t ofs, const void *buf, uint32_t n);
    /* the bytes written so far, of the total (may be NULL) */
    void (*progress)(void *ctx, uint32_t done, uint32_t total);
    uint8_t *buf;      /* the work buffer */
    uint32_t buf_size; /* a multiple of NGO_ALIGN */
} ngo_io_t;

/* Makes the file of ngo_layout()'s header h (its size is the caller's:
 * h->total bytes): the header's sector cleared first, the regions, the
 * header last. NULL when done, else what went wrong. */
const char *ngo_make(const ngo_io_t *io, ngo_header_t *h);

#ifdef __cplusplus
}
#endif

#endif
