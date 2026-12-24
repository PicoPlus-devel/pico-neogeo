/*
 * ngoTool's picture picker: see ngt_picker.h.
 */
#include "ngt_picker.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "miniz.h"
#include "ng.h"
#include "ng_internal.h" /* the CD's sound memory, for ng_synth_start() */
#include "ngcd_disc.h"
#include "ng_synth.h"
#include "ngo.h"
#include "ngt_convert.h"
#include "ngt_pictures.h"
#include "ngt_plat.h"

#define BIOS_ZIP_MAX (16u << 20)
#define Z80_HOT 32     /* the Z80's hot pages, as the board (and hosttest/ng_host) */
#define RATE 44100     /* ng_host's synthesis, started as it does */
#define X0 NGT_SHOWN_X /* the frame's columns that are shown: 304 of 320 */
#define SHOWN NGT_SHOWN_W
#if NG_W != NGT_FB_W || NG_H != NGT_SHOWN_H || SHOWN != NG_W - 16
#error "the frame's size"
#endif

/* --- The UniBIOS ---------------------------------------------------------------------- */

static uint8_t *read_file(const char *path, uint32_t max, uint32_t *size)
{
    ngt_stat_t st;
    if (ngt_stat(path, &st) != 0 || st.dir || st.size > max)
        return NULL;
    FILE *f = ngt_fopen(path, "rb");
    uint8_t *b = f ? (uint8_t *)malloc((size_t)st.size + 1) : NULL;
    const int ok = b && fread(b, 1, (size_t)st.size, f) == (size_t)st.size;
    if (f)
        fclose(f);
    if (!ok)
    {
        free(b);
        return NULL;
    }
    *size = (uint32_t)st.size;
    return b;
}

/* the zip's first *.rom of 128 KB (main.cpp zipRead() without a member) */
static uint8_t *bios_of_zip(const uint8_t *zip, uint32_t len)
{
    mz_zip_archive z;
    memset(&z, 0, sizeof(z));
    if (!mz_zip_reader_init_mem(&z, zip, len, 0))
        return NULL;
    uint8_t *out = NULL;
    const mz_uint n = mz_zip_reader_get_num_files(&z);
    for (mz_uint i = 0; i < n && !out; i++)
    {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z, i, &st) || st.m_is_directory || st.m_uncomp_size != NGT_BIOS_SIZE)
            continue;
        const size_t l = strlen(st.m_filename);
        if (l < 4 || strcasecmp(st.m_filename + l - 4, ".rom"))
            continue;
        out = (uint8_t *)malloc(NGT_BIOS_SIZE);
        if (out && !mz_zip_reader_extract_to_mem(&z, i, out, NGT_BIOS_SIZE, 0))
        {
            free(out);
            out = NULL;
        }
    }
    mz_zip_reader_end(&z);
    return out;
}

uint8_t *ngt_bios_file(const char *path)
{
    uint32_t n = 0;
    uint8_t *d = read_file(path, BIOS_ZIP_MAX, &n);
    if (!d)
        return NULL;
    if (n == NGT_BIOS_SIZE)
        return d;
    uint8_t *b = n >= 4 && !memcmp(d, "PK\3\4", 4) ? bios_of_zip(d, n) : NULL;
    free(d);
    return b;
}

static int has_word(const char *name, const char *word)
{
    const size_t n = strlen(word);
    for (const char *p = name; strlen(p) >= n; p++)
        if (!strncasecmp(p, word, n))
            return 1;
    return 0;
}

uint8_t *ngt_bios_in(const char *dir, int shared, char *from, size_t fromlen)
{
    char **names = ngt_list(dir);
    uint8_t *b = NULL;
    char path[NGT_PATH];
    for (char **p = names; p && *p && !b; p++)
        if (!strcasecmp(*p, "uni-bios.rom"))
        {
            ngt_join(path, sizeof(path), dir, *p);
            uint32_t n = 0;
            b = read_file(path, NGT_BIOS_SIZE, &n);
            if (b && n != NGT_BIOS_SIZE)
            {
                free(b);
                b = NULL;
            }
        }
    for (char **p = names; p && *p && !b; p++)
    {
        const size_t l = strlen(*p);
        if (l < 4 || strcasecmp(*p + l - 4, ".zip") || !has_word(*p, "bios") || (shared && !has_word(*p, "uni")))
            continue;
        ngt_join(path, sizeof(path), dir, *p);
        b = ngt_bios_file(path);
    }
    ngt_free_list(names);
    if (b)
        snprintf(from, fromlen, "%s", path);
    return b;
}

/* the entry of dir named name, case ignored */
static void join_ci(char *out, size_t n, const char *dir, const char *name)
{
    char **names = ngt_list(dir);
    const char *hit = name;
    for (char **p = names; p && *p; p++)
        if (!strcasecmp(*p, name))
        {
            hit = *p;
            break;
        }
    ngt_join(out, n, dir, hit);
    ngt_free_list(names);
}

uint8_t *ngt_bios_on_card(const char *root, char *from, size_t fromlen)
{
    char bios[NGT_PATH], roms[NGT_PATH], neogeo[NGT_PATH];
    join_ci(bios, sizeof(bios), root, "bios");
    uint8_t *b = ngt_bios_in(bios, 1, from, fromlen);
    if (b)
        return b;
    join_ci(roms, sizeof(roms), root, "roms");
    join_ci(neogeo, sizeof(neogeo), roms, "neogeo");
    return ngt_bios_in(neogeo, 0, from, fromlen);
}

/* the folder path is in */
static void parent_dir(const char *path, char *dir, size_t n)
{
    snprintf(dir, n, "%s", path);
    size_t l = strlen(dir);
    while (l > 1 && (dir[l - 1] == '/' || dir[l - 1] == NGT_SEP))
        dir[--l] = 0;
    while (l && dir[l - 1] != '/' && dir[l - 1] != NGT_SEP)
        l--;
    if (!l)
        snprintf(dir, n, ".");
    else
        dir[l > 1 ? l - 1 : 1] = 0;
}

uint8_t *ngt_find_bios(const char *root, const char *game_path, char *from, size_t fromlen)
{
    uint8_t *b = root ? ngt_bios_on_card(root, from, fromlen) : NULL;
    if (b || !game_path)
        return b;
    char dir[NGT_PATH];
    parent_dir(game_path, dir, sizeof(dir));
    return ngt_bios_in(dir, 0, from, fromlen);
}

/* updateAll's (pico-bootLoader updateAll.json) */
static const struct
{
    const char *name, *site, *env, *url;
    const char *member; /* the file in the download, a zip; NULL: the download is the file */
    uint32_t crc, size;
} bios_files[NGT_BIOS_FILES] = {
    {"uni-bios.rom", NGT_UNIBIOS_SITE, "NGT_UNIBIOS", "http://unibios.free.fr/download/uni-bios-40.zip", "uni-bios.rom",
     0xa7aab458u, NGT_BIOS_SIZE},
    {"sfix.sfix", "archive.org", "NGT_SFIX", "https://archive.org/download/mister_bios_db/NeoGeo.zip/sfix.sfix", NULL,
     0xc2ea0cfdu, NGT_BIOS_SIZE},
    {"sm1.sm1", "github.com", "NGT_SM1",
     "https://raw.githubusercontent.com/Abdess/retrobios/e9ef630b3afde71523b56c902bc79efda3abf4b4/bios/SNK/Neo%20Geo/"
     "sm1.sm1",
     NULL, 0x94416d67u, NGT_BIOS_SIZE},
    {"uni-bioscd.rom", NGT_UNIBIOS_SITE, "NGT_UNIBIOSCD", "http://unibios.free.fr/download/uni-bioscd-33.zip",
     "uni-bioscd.rom", 0xff3abc59u, NGT_BIOS_CD_SIZE},
};

const char *ngt_bios_name(int i)
{
    return bios_files[i].name;
}

const char *ngt_bios_site(int i)
{
    return bios_files[i].site;
}

uint32_t ngt_bios_size(int i)
{
    return bios_files[i].size;
}

/* name in the zip at path: a member of size bytes, stored or deflated
 * (main.cpp zipRead()) */
static int zip_holds(const char *path, const char *name, uint32_t size)
{
    uint32_t n = 0;
    uint8_t *d = read_file(path, BIOS_ZIP_MAX, &n);
    mz_zip_archive z;
    memset(&z, 0, sizeof(z));
    int hit = 0;
    if (d && mz_zip_reader_init_mem(&z, d, n, 0))
    {
        const int at = mz_zip_reader_locate_file(&z, name, NULL, 0); /* case ignored */
        mz_zip_archive_file_stat st;
        hit = at >= 0 && mz_zip_reader_file_stat(&z, (mz_uint)at, &st) && st.m_uncomp_size == size &&
              (st.m_method == 0 || st.m_method == MZ_DEFLATED);
        mz_zip_reader_end(&z);
    }
    free(d);
    return hit;
}

/* an MVS file in dir: loose, or in MAME's neogeo.zip (main.cpp mvsFile()) */
static int mvs_in(const char *dir, const char *name)
{
    char path[NGT_PATH];
    ngt_stat_t st;
    join_ci(path, sizeof(path), dir, name);
    if (ngt_stat(path, &st) == 0 && !st.dir && st.size == NGT_BIOS_SIZE)
        return 1;
    join_ci(path, sizeof(path), dir, "neogeo.zip");
    return ngt_stat(path, &st) == 0 && !st.dir && zip_holds(path, name, NGT_BIOS_SIZE);
}

/* the member of the zip (len bytes), NULL: the file itself, as a CD BIOS the
 * core knows */
static uint8_t *cd_bios_of(const uint8_t *d, uint32_t n, const char *member)
{
    uint8_t *b = NULL;
    if (!member)
    {
        if (n == NGT_BIOS_CD_SIZE && (b = (uint8_t *)malloc(n)) != NULL)
            memcpy(b, d, n);
    }
    else
    {
        mz_zip_archive z;
        memset(&z, 0, sizeof(z));
        if (!mz_zip_reader_init_mem(&z, d, n, 0))
            return NULL;
        const int at = mz_zip_reader_locate_file(&z, member, NULL, 0); /* case ignored */
        mz_zip_archive_file_stat st;
        if (at >= 0 && mz_zip_reader_file_stat(&z, (mz_uint)at, &st) && st.m_uncomp_size == NGT_BIOS_CD_SIZE &&
            (b = (uint8_t *)malloc(NGT_BIOS_CD_SIZE)) != NULL &&
            !mz_zip_reader_extract_to_mem(&z, (mz_uint)at, b, NGT_BIOS_CD_SIZE, 0))
        {
            free(b);
            b = NULL;
        }
        mz_zip_reader_end(&z);
    }
    if (b && ng_cd_bios_kind((const uint16_t *)b) == NG_CD_BIOS_UNKNOWN)
    {
        free(b);
        b = NULL;
    }
    return b;
}

/* The CD BIOSes the board takes, in its order (main.cpp cdBiosNames,
 * cdBiosFind()): a file of 512 KB, or the member of a zip */
static const struct
{
    const char *file, *member; /* file: a name, or a prefix when it ends in '*' (then ".zip") */
} cd_bios_names[] = {
    {"uni-bioscd.rom", NULL}, {"uni-bioscd*", "uni-bioscd.rom"}, {"neocd.bin", NULL},
    {"neocdz.zip", "neocd.bin"}, {"top-sp1.bin", NULL},          {"front-sp1.bin", NULL},
    {"neocd.zip", "top-sp1.bin"}, {"neocd.zip", "front-sp1.bin"},
};
#define NCD_BIOS (sizeof(cd_bios_names) / sizeof(cd_bios_names[0]))

uint8_t *ngt_cd_bios_file(const char *path)
{
    uint32_t n = 0;
    uint8_t *d = read_file(path, BIOS_ZIP_MAX, &n), *b = NULL;
    if (d && n >= 4 && !memcmp(d, "PK\3\4", 4))
        for (size_t k = 0; k < NCD_BIOS && !b; k++)
            b = cd_bios_names[k].member ? cd_bios_of(d, n, cd_bios_names[k].member) : NULL;
    else if (d)
        b = cd_bios_of(d, n, NULL);
    free(d);
    return b;
}

uint8_t *ngt_cd_bios_in(const char *dir, char *from, size_t fromlen)
{
    char **list = ngt_list(dir);
    char path[NGT_PATH] = "";
    uint8_t *b = NULL;
    for (size_t k = 0; k < NCD_BIOS && !b; k++)
        for (char **p = list; p && *p && !b; p++)
        {
            const char *f = cd_bios_names[k].file;
            const size_t fl = strlen(f), l = strlen(*p);
            const int match = f[fl - 1] == '*' ? l >= fl - 1 + 4 && !strncasecmp(*p, f, fl - 1) &&
                                                     !strcasecmp(*p + l - 4, ".zip")
                                               : !strcasecmp(*p, f);
            if (!match)
                continue;
            ngt_join(path, sizeof(path), dir, *p);
            uint32_t n = 0;
            uint8_t *d = read_file(path, cd_bios_names[k].member ? BIOS_ZIP_MAX : NGT_BIOS_CD_SIZE, &n);
            b = d ? cd_bios_of(d, n, cd_bios_names[k].member) : NULL;
            free(d);
        }
    ngt_free_list(list);
    if (b)
        snprintf(from, fromlen, "%s", path);
    return b;
}

static uint8_t *cd_bios_on_card(const char *root, char *from, size_t fromlen)
{
    char bios[NGT_PATH], roms[NGT_PATH], cd[NGT_PATH];
    join_ci(bios, sizeof(bios), root, "bios");
    uint8_t *b = ngt_cd_bios_in(bios, from, fromlen);
    if (b)
        return b;
    join_ci(roms, sizeof(roms), root, "roms");
    join_ci(cd, sizeof(cd), roms, "neogeocd");
    return ngt_cd_bios_in(cd, from, fromlen);
}

uint8_t *ngt_find_cd_bios(const char *root, const char *where, char *from, size_t fromlen)
{
    uint8_t *b = root ? cd_bios_on_card(root, from, fromlen) : NULL;
    if (b || !where)
        return b;
    if ((b = ngt_cd_bios_in(where, from, fromlen)) != NULL)
        return b;
    char dir[NGT_PATH];
    parent_dir(where, dir, sizeof(dir));
    return ngt_cd_bios_in(dir, from, fromlen);
}

int ngt_bios_missing(const char *root)
{
    char from[NGT_PATH], bios[NGT_PATH], roms[NGT_PATH], neogeo[NGT_PATH], cd[NGT_PATH];
    int missing = 0;
    uint8_t *b = ngt_bios_on_card(root, from, sizeof(from));
    if (!b)
        missing |= 1 << NGT_BIOS_UNI;
    free(b);
    join_ci(bios, sizeof(bios), root, "bios");
    join_ci(roms, sizeof(roms), root, "roms");
    join_ci(neogeo, sizeof(neogeo), roms, "neogeo");
    for (int i = NGT_BIOS_SFIX; i <= NGT_BIOS_SM1; i++)
        if (!mvs_in(bios, bios_files[i].name) && !mvs_in(neogeo, bios_files[i].name))
            missing |= 1 << i;
    join_ci(cd, sizeof(cd), roms, "neogeocd");
    ngt_stat_t st;
    if (ngt_stat(cd, &st) == 0 && st.dir)
    {
        if (!(b = cd_bios_on_card(root, from, sizeof(from))))
            missing |= 1 << NGT_BIOS_CD;
        free(b);
    }
    return missing;
}

uint8_t *ngt_bios_download(const char *root, int i, int (*progress)(void *, uint64_t, uint64_t), void *ctx,
                           char *path, size_t pathlen, char *err, size_t errlen)
{
    uint8_t *got = NULL, *out = NULL;
    size_t len = 0;
    int status = 0, at = -1;
    char why[256];
    const uint32_t size = bios_files[i].size;
    path[0] = 0;
    const char *url = getenv(bios_files[i].env); /* tests: another address */
    if (!url || !*url)
        url = bios_files[i].url;
    if (ngt_fetch(url, BIOS_ZIP_MAX, 30, progress, ctx, &got, &len, &status, why, sizeof(why)) != 0)
    {
        snprintf(err, errlen, "%s: %s", url, why);
        return NULL;
    }
    if (!bios_files[i].member)
    {
        if (len == size)
            out = got, got = NULL, at = 0;
    }
    else
    {
        mz_zip_archive z;
        memset(&z, 0, sizeof(z));
        if (mz_zip_reader_init_mem(&z, got, len, 0))
        {
            at = mz_zip_reader_locate_file(&z, bios_files[i].member, NULL, 0);
            mz_zip_archive_file_stat st;
            if (at >= 0 && (!mz_zip_reader_file_stat(&z, (mz_uint)at, &st) || st.m_uncomp_size != size))
                at = -1;
            if (at >= 0 && (out = (uint8_t *)malloc(size)) != NULL &&
                !mz_zip_reader_extract_to_mem(&z, (mz_uint)at, out, size, 0))
            {
                free(out);
                out = NULL;
            }
            mz_zip_reader_end(&z);
        }
    }
    free(got);
    if (!out || mz_crc32(MZ_CRC32_INIT, out, size) != bios_files[i].crc)
    {
        if (at < 0 && bios_files[i].member)
            snprintf(err, errlen, "%s: no %s of %u KB in it", url, bios_files[i].member, (unsigned)(size >> 10));
        else if (at < 0)
            snprintf(err, errlen, "%s: not a file of %u KB", url, (unsigned)(size >> 10));
        else
            snprintf(err, errlen, "%s: not the %s expected", url, bios_files[i].name);
        free(out);
        return NULL;
    }
    if (progress && progress(ctx, len, len))
    {
        snprintf(err, errlen, "%s", "stopped");
        free(out);
        return NULL;
    }
    char bios[NGT_PATH];
    join_ci(bios, sizeof(bios), root, "bios");
    join_ci(path, pathlen, bios, bios_files[i].name);
    if (ngt_mkdirs(bios) != 0 || ngt_write_whole(path, out, size) != 0)
    {
        snprintf(err, errlen, "%s cannot be written", path);
        free(out);
        return NULL;
    }
    return out;
}

/* --- Running a game ------------------------------------------------------------------- */

static uint16_t fb[NG_W * NG_H];
static uint16_t vram_cold[NG_VRAM_COLD];
static uint16_t palette_ram[NG_PALETTE_WORDS];

int ngt_run_attract(const uint8_t *copy, const uint8_t *bios, int first, int step, int last,
                    int (*frame)(void *ctx, int f, const uint16_t *fb), void *ctx)
{
    const ngo_header_t *h = (const ngo_header_t *)copy;
    if (!ngo_check(h) || step < 1)
        return 0;
    ng_rom_t rom;
    memset(&rom, 0, sizeof(rom));
    rom.bios = (const uint16_t *)bios;
    const char *machine = ngt_machine(h->set);
    rom.prot = ng_protection(machine);
    rom.fix_bank = ng_fix_banking(machine);
    rom.p = (const uint16_t *)(copy + h->ofs[NGO_P]);
    rom.p_size = h->size[NGO_P];
    rom.m1 = copy + h->ofs[NGO_M1];
    rom.m1_size = h->size[NGO_M1];
    rom.s = copy + h->ofs[NGO_S];
    rom.s_size = h->size[NGO_S];
    rom.c = copy + h->ofs[NGO_C];
    rom.c_size = h->size[NGO_C];
    rom.va = copy + h->ofs[NGO_VA];
    rom.va_size = h->size[NGO_VA];
    rom.vb = h->size[NGO_VB] ? copy + h->ofs[NGO_VB] : NULL;
    rom.vb_size = h->size[NGO_VB];
    if (rom.prot == NG_PROT_PVC && !(rom.cart_ram = (uint16_t *)calloc(NG_CART_RAM_WORDS, sizeof(uint16_t))))
        return 0;
    /* as hosttest/ng_host sets the machine up, so that its frames are these */
    memset(vram_cold, 0, sizeof(vram_cold));
    memset(palette_ram, 0, sizeof(palette_ram));
    ng_init();
    ng_set_framebuffer(fb, NG_W);
    ng_set_vram_cold(vram_cold);
    ng_set_palette_ram(palette_ram);
    void *hot = NULL;
    int ok = ng_start(&rom);
    if (ok)
    {
        hot = malloc(ng_z80_hot_bytes(Z80_HOT));
        ng_set_z80_hot(hot, hot ? Z80_HOT : 0);
        ng_synth_start(rom.va, rom.va_size, rom.vb, rom.vb_size, RATE);
        ng_synth_mask(0xf);
        for (int f = 0; f <= last; f++)
        {
            ng_run_frame(0);
            ng_ym_take_log(); /* no sound: the log taken, as the synthesis would */
            if (f >= first && (f - first) % step == 0 && frame(ctx, f, fb))
                break;
        }
        ng_set_z80_hot(NULL, 0);
    }
    free(hot);
    free(rom.cart_ram);
    return ok;
}

/* --- Running a disc ------------------------------------------------------------------- */

typedef struct
{
    FILE *f;
    uint64_t size;
} disc_file_t;

static void *disc_open_file(const char *path)
{
    ngt_stat_t st;
    disc_file_t *d = ngt_stat(path, &st) == 0 && !st.dir ? (disc_file_t *)malloc(sizeof(disc_file_t)) : NULL;
    if (!d)
        return NULL;
    d->size = st.size;
    if (!(d->f = ngt_fopen(path, "rb")))
    {
        free(d);
        return NULL;
    }
    return d;
}

static uint64_t disc_size(void *f)
{
    return ((disc_file_t *)f)->size;
}

static uint32_t disc_read_at(void *f, uint64_t off, void *dst, uint32_t len)
{
    FILE *h = ((disc_file_t *)f)->f;
    return ngt_seek(h, off) == 0 ? (uint32_t)fread(dst, 1, len, h) : 0;
}

static void disc_close_file(void *f)
{
    fclose(((disc_file_t *)f)->f);
    free(f);
}

static void *disc_alloc(uint32_t n)
{
    return malloc(n);
}

/* The discs that ask something at their first start (whether to format the
 * backup memory, or keep saves there), which holds up their attract mode: B
 * (no) at this frame, for six frames, as tools/pictures_cd.txt gives it */
static const struct
{
    const char *name; /* how the sheet's name starts */
    int frame;
    uint32_t in;
} disc_keys[] = {
    {"Big Tournament Golf", 2300, NG_IN_B},
    {"Galaxy Fight", 2400, NG_IN_B},
};

typedef struct
{
    ng_cd_t cd;
    uint16_t prg[NG_CD_PRG_BYTES / 2];
    uint8_t spr[NG_CD_SPR_BYTES], pcm[NG_CD_PCM_BYTES], z80[NG_CD_Z80_BYTES], fix[NG_CD_FIX_BYTES];
    uint8_t sectors[NG_CD_SECTOR_BUF_BYTES], bram[NG_CD_BRAM_BYTES], data[NG_CD_DATA_BYTES];
    int16_t audio[NG_CD_AUDIO_BYTES / 2];
} cd_machine_t;

int ngt_run_disc(const char *cue, const uint8_t *bios, int first, int step, int last,
                 int (*frame)(void *ctx, int f, const uint16_t *fb), void *ctx, char *why, size_t whylen)
{
    static const ngcd_io_t io = {disc_open_file, disc_size, disc_read_at, disc_close_file, disc_alloc, free};
    char path[NGT_PATH];
    snprintf(path, sizeof(path), "%s", cue);
#ifdef _WIN32
    for (char *p = path; *p; p++) /* ngcd_disc.c splits a path at '/' */
        if (*p == '\\')
            *p = '/';
#endif
    const char *name = strrchr(path, '/');
    name = name ? name + 1 : path;
    uint32_t key = 0;
    int key_at = 0;
    for (size_t i = 0; i < sizeof(disc_keys) / sizeof(disc_keys[0]); i++)
        if (!strncmp(name, disc_keys[i].name, strlen(disc_keys[i].name)))
            key = disc_keys[i].in, key_at = disc_keys[i].frame;
    if (step < 1 || !ngcd_disc_open(path, &io))
    {
        snprintf(why, whylen, "%s", "the disc cannot be read");
        return 0;
    }
    cd_machine_t *m = (cd_machine_t *)calloc(1, sizeof(cd_machine_t));
    int ok = 0;
    if (m)
    {
        ng_cd_t *c = &m->cd;
        c->bios = (const uint16_t *)bios;
        c->prg = m->prg;
        c->spr = m->spr;
        c->pcm = m->pcm;
        c->z80 = m->z80;
        c->fix = m->fix;
        c->sectors = m->sectors;
        c->bram = m->bram;
        c->data = m->data;
        c->audio = m->audio;
        c->region = NG_CD_REGION_US;
        c->disc = ngcd_disc();
        ng_cd_bram_new(m->bram, ng_cd_bios_kind(c->bios), c->region);
        /* as hosttest/ng_host sets the machine up, so that its frames are these */
        memset(vram_cold, 0, sizeof(vram_cold));
        memset(palette_ram, 0, sizeof(palette_ram));
        ng_init();
        ng_set_framebuffer(fb, NG_W);
        ng_set_vram_cold(vram_cold);
        ng_set_palette_ram(palette_ram);
        ok = ng_start_cd(c);
    }
    if (!ok)
        snprintf(why, whylen, "%s", m ? "the CD BIOS does not start" : "out of memory");
    else
    {
        void *hot = malloc(ng_z80_hot_bytes(Z80_HOT));
        ng_set_z80_hot(hot, hot ? Z80_HOT : 0);
        ng_synth_start(ng.rom.va, ng.rom.va_size, ng.rom.vb, ng.rom.vb_size, RATE);
        ng_synth_mask(0xf);
        for (int f = 0; f <= last; f++)
        {
            ng_run_frame(key && f >= key_at && f < key_at + 6 ? key : 0);
            ng_ym_take_log();
            if (f >= first && (f - first) % step == 0 && frame(ctx, f, fb))
                break;
        }
        ng_set_z80_hot(NULL, 0);
        ng_init(); /* nothing of m and the disc stays in use */
        free(hot);
    }
    free(m);
    ngcd_disc_close();
    return ok;
}

/* --- The picture ---------------------------------------------------------------------- */

#define MAX_TAPS 4 /* sources a destination pixel spans: 304/128 and 224/96, under 3.4 */

typedef struct
{
    int n, at[MAX_TAPS];
    double w[MAX_TAPS];
} taps_t;

/* mkpictures.py weights(): per destination pixel the source pixels and
 * their shares, in the same order and arithmetic (doubles), so that the
 * pictures are the same to the bit */
static void weights(int n_src, int n_dst, taps_t *out)
{
    const double s = (double)n_src / n_dst;
    for (int i = 0; i < n_dst; i++)
    {
        const double a = i * s, b = (i + 1) * s;
        taps_t *t = &out[i];
        t->n = 0;
        for (int j = (int)a; j < b - 1e-9 && t->n < MAX_TAPS; j++)
        {
            const double lo = a > j ? a : j, hi = b < j + 1 ? b : j + 1;
            t->at[t->n] = j;
            t->w[t->n++] = (hi - lo) / s;
        }
    }
}

void ngt_shrink(const uint16_t *src, uint16_t *pic)
{
    static taps_t wx[NGT_PIC_W], wy[NGT_PIC_H];
    static int ready;
    if (!ready)
    {
        weights(SHOWN, NGT_PIC_W, wx);
        weights(NG_H, NGT_PIC_H, wy);
        ready = 1;
    }
    for (int dy = 0; dy < NGT_PIC_H; dy++)
        for (int dx = 0; dx < NGT_PIC_W; dx++)
        {
            double acc[3] = {0, 0, 0};
            const taps_t *ty = &wy[dy], *tx = &wx[dx];
            for (int i = 0; i < ty->n; i++)
            {
                const uint16_t *row = src + ty->at[i] * NG_W + X0;
                for (int k = 0; k < tx->n; k++)
                {
                    const uint16_t p = row[tx->at[k]];
                    const double f = ty->w[i] * tx->w[k];
                    /* the 8-bit levels of hosttest/ng_host's PPM frames */
                    acc[0] += (double)(((p >> 10) & 31) * 255 / 31) * f;
                    acc[1] += (double)(((p >> 5) & 31) * 255 / 31) * f;
                    acc[2] += (double)((p & 31) * 255 / 31) * f;
                }
            }
            int c[3];
            for (int j = 0; j < 3; j++)
            {
                c[j] = (int)(acc[j] * 31 / 255 + 0.5);
                if (c[j] > 31)
                    c[j] = 31;
            }
            pic[dy * NGT_PIC_W + dx] = (uint16_t)(c[0] << 10 | c[1] << 5 | c[2]);
        }
}

void ngt_pic_file(const uint16_t *pic, uint8_t *out)
{
    out[0] = NGT_PIC_W & 0xff;
    out[1] = NGT_PIC_W >> 8;
    out[2] = NGT_PIC_H & 0xff;
    out[3] = NGT_PIC_H >> 8;
    for (int i = 0; i < NGT_PIC_W * NGT_PIC_H; i++)
    {
        out[4 + 2 * i] = (uint8_t)(pic[i] & 0xff);
        out[5 + 2 * i] = (uint8_t)(pic[i] >> 8);
    }
}

int ngt_picker_write(const char *root, const ngt_game_t *g, int kind, const uint16_t *pic, ngt_log_fn log, void *ctx,
                     char *err, size_t errlen)
{
    char names[64][16];
    int own = 0;
    const int n = ngt_picture_names(g->id, g->set, 1, names, 64, &own);
    uint8_t file[NGT_PIC_FILE];
    ngt_pic_file(pic, file);
    return ngt_pictures_pick(root, names, n, own, kind, file, sizeof(file), log, ctx, err, errlen);
}

int ngt_picker_write_disc(const char *root, const char *disc, int kind, const uint16_t *pic, ngt_log_fn log, void *ctx,
                          char *err, size_t errlen)
{
    uint8_t file[NGT_PIC_FILE];
    ngt_pic_file(pic, file);
    return ngt_pictures_pick_disc(root, disc, kind, file, sizeof(file), log, ctx, err, errlen);
}
