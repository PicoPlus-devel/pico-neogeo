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
/* the program's rest in Darksoft's SMA and PVC games: after prom */
#define NGO_PROM1 "prom1"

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

/* A NeoSD .neo file (TerraOnion's format, also Geolith's and MiSTer's): a
 * 4 KB header, then P, S, M, V1, V2 and C back to back. The data is
 * Darksoft's but for the graphics' byte order, which neo_c_order() turns
 * into Darksoft's before the copy is made. */
#define NEO_HEADER 4096u

typedef struct
{
    uint32_t ofs[NGO_REGIONS];  /* in the .neo file, the regions in NGO's order */
    uint32_t size[NGO_REGIONS]; /* 0: none */
    uint32_t year;
    uint32_t ngh;               /* its hex digits are the NGH number: 0x242 is NGH 242 */
    char name[34], maker[18];
} neo_info_t;

/* 1: hdr (the file's first 128 bytes) is a cartridge's .neo header whose
 * regions lie within file_size bytes. A Neo Geo CD's .neo (no program in
 * it) is not one. */
int neo_parse(const uint8_t *hdr, uint32_t file_size, neo_info_t *info);

/* n bytes of a .neo's graphics, from a multiple of 4, into Darksoft's order:
 * the middle two bytes of every four swapped */
void neo_c_order(uint8_t *buf, uint32_t n);

/* The MAME set's name of a .neo file's name: what its last (parentheses)
 * hold, as NeoSD names them ("Metal Slug 2 (mslug2).neo"), else the name
 * without ".neo". Empty when it does not fit n. */
void neo_set_name(const char *file, char *set, uint32_t n);

/* MiSTer's romsets.xml (its list of the Darksoft pack's folders) or a
 * game's own romset.xml (homebrew comes with one): a game's entry. */
typedef struct
{
    uint32_t vromb_offset; /* V-B from here in vroma0, 0: not given */
    char name[24];         /* its first name */
    char title[61];        /* altname */
    char maker[48];        /* publisher */
    char year[8];
} ngo_romset_t;

/* The <romset> of xml (NUL-terminated) that names set among its names, or
 * with set NULL the first one (a game's own romset.xml). 1: found. */
int ngo_romset(const char *xml, const char *set, ngo_romset_t *rs);

/* A Darksoft folder without vromb0 whose vroma0 (va bytes) holds V-B too,
 * from split on: the regions' sizes, size[NGO_VA] = va on entry. The split
 * is the table's (ng_games[].vb_kb, in KB), else the folder's romset.xml,
 * else MiSTer's romsets.xml; 0 or none within vroma0 leaves V-B empty
 * (the machine then plays B from A). Returns the split, 0: none. */
uint32_t ngo_vb_split(uint32_t *size, uint32_t table_kb, const ngo_romset_t *own, const ngo_romset_t *list);

#ifdef __cplusplus
}
#endif

#endif
