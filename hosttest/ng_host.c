/*
 * Host harness for the Neo-Geo core: loads a Darksoft folder, runs it,
 * dumps frames as PPM and the sound as WAV, and reports what the machine
 * did.
 *
 *   ./hosttest/ng_host <set-dir> <frames> [options]
 *
 * <set-dir> is a Darksoft folder (prom, crom0, srom, m1rom, vroma0,
 * vromb0 if the set has it), a NeoSD .neo file, a game's optimized copy
 * (<set>.NGO, ngo.h), or a MAME set: its zip (<set>.zip) or its files
 * unpacked into a folder (ngmame.h). A MAME set is made into its optimized
 * copy first, in the --out folder (or --make-ngo FILE), as the board makes
 * it; its parent's zip or folder is looked for beside it.
 * The BIOS is UniBIOS: --bios FILE (the .rom, or a .zip holding
 * uni-bios.rom), by default uni-bios-40.zip or uni-bios.rom beside the
 * folder. See hosttest/README.md for examples.
 *
 * Options:
 *   --out DIR      where frames go (default hosttest/out)
 *   --dump N       every Nth frame as DIR/frame_NNNNN.ppm (320x224)
 *   --wav FILE     the sound, stereo 16-bit at the output rate
 *   --synth fm|ymfm  the synthesis: ng_synth.c (MAME 0.229's fm.cpp, the
 *                  board's; default) or ymfm (today's MAME, the reference,
 *                  at the FM rate 55,556 Hz)
 *   --rate R       ng_synth.c's output rate (default 44100)
 *   --ymlog F G    print the YM2610 register writes of frames F..G
 *   --mask M       the parts that sound (hex: 1 FM, 2 SSG, 4 ADPCM-A,
 *                  8 ADPCM-B; default f)
 *   --hash FILE    per frame, a CRC32 of the 68000's RAM, the video RAM, the
 *                  palette, the Z80's RAM and the picture (comparing two
 *                  builds of the core)
 *   --state-hash FILE  per frame, the machine state's CRC (ng_state_crc()),
 *                  as a board's stats build prints it every 60 frames
 *   --start F      press start (player 1) at frame F, for 6 frames
 *   --keys F:MASK  hold inputs MASK (NG_IN_*, hex) from frame F for 6 frames
 *   --hold MASK F G  hold inputs MASK (hex) from frame F to frame G (up to 8)
 *   --play F       from frame F: moves and buttons in a fixed pattern
 *   --right        with --play: right three moves of four (the side-scrollers
 *                  get on)
 *   --continue N   with --play: Start pressed every N frames as well (to go
 *                  on after a game over; the paging study's long traces)
 *   --reset F      press the reset button at frame F
 *   --stats        a line per second with what the machine did
 *   --trace FILE   per frame, the sprite tiles drawn, foreseen at the
 *                  picture's first line, and foreseen with a margin (ng.h
 *                  NG_TRACE_*), for the paging study (hosttest/pagesim.c).
 *                  Binary, all uint32: "NGT2", the graphics' bytes, the
 *                  margin; then per frame its number and per set the tiles
 *                  that came and went since the frame before: n_add, n_del,
 *                  the added, the gone
 *   --profile FILE the 68000's instructions per 4 KB page and per handler
 *   --pcs F        print the CPUs' PCs at the end of frames F..F+59
 *   --no-sound     no synthesis (the core still runs the Z80 and the flags)
 *   --video FILE   every frame as raw RGB24 (320x224), for
 *                  ffmpeg -f rawvideo -pix_fmt rgb24 -s 320x224 -r 59.185 -i FILE
 *   --make-ngo FILE  write the folder's optimized copy (ngo.h) to FILE and
 *                  stop; the game's argument may be such a file instead of
 *                  a folder (the BIOS then from the file's folder's parent)
 *   --mame-set NAME  a MAME set's name, when its zip's or folder's is not
 *   --mame-parent PATH  one more zip or folder to look for its files in
 *                  (up to 2)
 *   --ramlog FILE N  append the 68000's RAM (64 KB, big-endian) every N frames
 *   --poke A=V     from --play's frame on, the RAM byte at 68000 address A
 *                  set to V before every frame (up to 8; the paging study's
 *                  long traces: endless lives and the like)
 *   --live         play in a window, in real time, with sound and input from
 *                  the keyboard and game controllers (hosttest/host_sdl.c;
 *                  built when SDL2 is installed). <frames> 0 runs until the
 *                  window is closed. The other options still apply.
 *   --scale N      with --live: the window N times the picture (default 3)
 *   --mvs NAME     the MVS (the arcade board) instead of the AES: NAME the
 *                  BIOS in neogeo.zip (MAME's set: sp-s2.sp1 Europe,
 *                  sp-u2.sp1 US, vs-bios.rom Japan, ...), or uni for the
 *                  UniBIOS (as --bios) on the MVS; sfix.sfix and sm1.sm1 from
 *                  the zip as well. The zip is the one beside the UniBIOS
 *                  (the game folder's parent), or --neogeo-zip FILE. Coins:
 *                  --keys F:100000 (player 1), 200000 (player 2); live, the
 *                  Select key (5) is the coin, F2 the test button, 9 the
 *                  service coin
 *   --backup FILE  with --mvs: the backup RAM (64 KB, MAME's saveram file),
 *                  from FILE if it is there, else cleared; saved to FILE at
 *                  the end if it is new or the game changed it
 *   --dips HEX     with --mvs: the DIP switches on (bit n: switch n + 1)
 *   --rtc T        with --mvs: the calendar's start, YYYYMMDDhhmmss or now
 *                  (default 20260101120000: the frames the same each run)
 *   --memcard FILE an AES memory card in the slot (2 KB), from FILE if it
 *                  is there, else a new one, formatted (ng_memcard_format());
 *                  saved to FILE at the end if it is new or the game changed
 *                  it
 *   --dumpram F    write the 68000's RAM (big-endian, as the 68000 sees it)
 *                  and the video RAM at the end of frame F as DIR/ram_F.bin
 *                  and DIR/vram_F.bin
 *
 * Run as the board does (these give the same frames and sound):
 *   --paced        the drawing in step with the display; counts rows drawn
 *                  out of order
 *   --async-draw   the rows handed over as to the board's core 1 and drawn
 *                  only when the 68000 waits for them; counts the waits
 *   --tick N       with --async-draw: 0..N-1 rows drawn as they are handed
 *                  over (pseudo-random), as the other core would
 *   --fetch        the sprites' rows fetched ahead, as the board
 *   --c-split N    the graphics from byte N in a second buffer (as split
 *                  between flash and PSRAM)
 *   --z80-hot N    N of the Z80's program pages kept as the board's hot
 *                  pages (0 none)
 * As a board's limits (these change the output):
 *   --vstream CACHE_KB,KB_A_FRAME  the samples through a cache of CACHE_KB,
 *                  KB_A_FRAME read into it a frame, the sound made a frame
 *                  after the machine (the board when they do not fit)
 *   --va-limit N   only the first N bytes of the ADPCM-A samples (the rest
 *                  silent)
 *   --draw-every N only every Nth frame drawn (a board running late)
 *   --cpager CACHE_KB,PAGE_KB[,STATIC_KB]  the sprites' graphics through the
 *                  pager (neogeo/ng_cpager.h): STATIC_KB stay, the rest in
 *                  pages through a cache, from a model of the card; the
 *                  machine runs the same, pictures differ where rows pop in
 *   --card spi|sdio12|sdio20  the card's model (--cpager; pagesim's)
 *   --slack MS     a hold's time per frame that shows no picture twice
 *   --popins FILE  per frame with pop-in: frame, rows, mid-picture writes
 *   --board-audio  the board's sound: 735 samples a frame at 44.1 kHz
 *
 * The Neo Geo CD: <set-dir> "cd" and
 *   --disc CUE     the disc in the drive (a .cue with its .bin/.iso/.wav
 *                  files; without it the drive is empty); the loads are
 *                  listed at the end (frames reading, sectors)
 *   --cd-autoplay  the presses of the board's NG_AUTOPLAY for a disc
 *                  (main.cpp's autoplayKeysCd()): START every 150 frames
 *                  from 1500 to 4500, play from 1500; at 9000 the machine
 *                  off and on with loads x2, and the same again
 *   --cd-autoplay-x1  the power cycle at 9000 keeps the loads at the
 *                  drive's speed (the board's NG_AUTOPLAY_X1)
 *   --cd-autoplay-cycle  after frame 9000 the machine off and on every
 *                  9000 frames, the same presses again (the board's
 *                  NG_AUTOPLAY_CYCLE): a long run of loads and play
 *   --cd-speed N   the CDZ's and the UniBIOS's data sectors N times as fast
 *   --cd-save-loads DIR  the CD's memory a second after each load:
 *                  loadNN_prg.bin, loadNN_spr.bin (sprites, fix, samples)
 *   --cd-bios FILE the CD BIOS (512 KB: uni-bioscd.rom, neocd.bin,
 *                  top-sp1.bin, front-sp1.bin, or a zip holding one)
 *   --cd-region R  jp, us (the default) or eu
 *   --bram FILE    the backup RAM (8 KB), from FILE if it is there (else
 *                  new), saved to it at the end if the machine wrote it
 *
 * The summary at the end gives the host time per frame of the core and of
 * the synthesis (build with OPT=-O2 for timings).
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "miniz.h"
#include "ng.h"
#include "ng_internal.h" /* --hash */
#include "ng_synth.h"
#include "ng_cpager.h"
#include "ng_vcache.h"
#include "ng_ymfm.h"
#include "ngo.h"
#include "ngmame.h"
#include "ngt_convert.h"
#include "ng_games.h"
#include "ngcd_disc.h"
#ifdef HOST_SDL
#include "host_sdl.h"
#endif

#include "ng_m68k_dispatch.h"
#include "ng_m68k_names.h"

#define MAX_HOLDS 8

/* --- Files -------------------------------------------------------------------- */

static uint8_t *read_file(const char *path, uint32_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc(n > 0 ? (size_t)n : 1);
    if (n > 0 && fread(buf, 1, (size_t)n, f) != (size_t)n)
    {
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *size = (uint32_t)n;
    return buf;
}

static uint8_t *read_in(const char *dir, const char *name, uint32_t *size)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return read_file(path, size);
}

/* the table's game of a set or of Darksoft's name for its folder; -1: none */
static int table_game(const char *set)
{
    for (int i = 0; i < NG_GAME_COUNT; i++)
        if (!strcasecmp(ng_games[i].name, set))
            return i;
    for (int i = 0; i < NG_ALIAS_COUNT; i++)
        if (!strcasecmp(ng_game_aliases[i].folder, set))
            return ng_game_aliases[i].game;
    return -1;
}

/* the set's protection chip and fix banks (ng_rom_t.prot, .fix_bank) */
static void set_cartridge(const char *set, ng_rom_t *rom)
{
    const int g = table_game(set);
    const char *machine = g >= 0 ? ng_machine_names[ng_games[g].machine] : NULL;
    rom->prot = ng_protection(machine);
    rom->fix_bank = ng_fix_banking(machine);
}

/* the last name of a path, without trailing slashes */
static void path_name(const char *path, char *name, size_t len)
{
    const char *e = path + strlen(path);
    while (e > path && e[-1] == '/')
        e--;
    const char *b = e;
    while (b > path && b[-1] != '/')
        b--;
    snprintf(name, len, "%.*s", (int)(e - b), b);
}

/* A Darksoft (or MiSTer) folder without vromb0 whose vroma0 holds V-B too
 * (ngo_vb_split()): the split by the table, the folder's own romset.xml or
 * MiSTer's romsets.xml beside the folder. size: the regions' (V-A on entry
 * vroma0's), V-A and V-B set when split. own: the folder's romset entry, if
 * it has one (its title for a set the table lacks). */
static uint32_t darksoft_split(const char *dir, uint32_t *size, ngo_romset_t *own)
{
    char set[256], path[4096];
    const char *e = dir + strlen(dir);
    while (e > dir && e[-1] == '/')
        e--;
    const char *b = e;
    while (b > dir && b[-1] != '/')
        b--;
    snprintf(set, sizeof(set), "%.*s", (int)(e - b), b);
    const int g = table_game(set);
    const uint32_t kb = g >= 0 ? ng_games[g].vb_kb : 0;
    ngo_romset_t list;
    int has_own = 0, has_list = 0;
    uint32_t n;
    snprintf(path, sizeof(path), "%s/romset.xml", dir);
    char *x = (char *)read_file(path, &n);
    if (x)
    {
        x = (char *)realloc(x, n + 1);
        x[n] = 0;
        has_own = ngo_romset(x, NULL, own);
        free(x);
    }
    if (!has_own)
        memset(own, 0, sizeof(*own));
    snprintf(path, sizeof(path), "%.*sromsets.xml", (int)(b - dir), dir);
    if (b == dir)
        snprintf(path, sizeof(path), "romsets.xml");
    if (g < 0 && !has_own && (x = (char *)read_file(path, &n))) /* the table has the pack's own */
    {
        x = (char *)realloc(x, n + 1);
        x[n] = 0;
        has_list = ngo_romset(x, set, &list);
        free(x);
    }
    const uint32_t split = ngo_vb_split(size, kb, has_own ? own : NULL, has_list ? &list : NULL);
    if (split)
        printf("%s: V-B from %#x in vroma0 (%s)\n", dir, split,
               kb ? "the table" : has_own ? "its romset.xml" : "MiSTer's romsets.xml");
    return split;
}

/* the CD BIOS: the file, or the first of the known names in a zip */
static uint8_t *read_cd_bios(const char *path)
{
    static const char *const names[] = {"uni-bioscd.rom", "uni-bioscd33.rom", "neocd.bin", "top-sp1.bin",
                                        "front-sp1.bin"};
    uint32_t size = 0;
    uint8_t *data = NULL;
    const size_t len = strlen(path);
    if (len > 4 && strcasecmp(path + len - 4, ".zip") == 0)
    {
        mz_zip_archive zip;
        memset(&zip, 0, sizeof(zip));
        if (!mz_zip_reader_init_file(&zip, path, 0))
            return NULL;
        for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]) && !data; i++)
        {
            size_t n = 0;
            data = (uint8_t *)mz_zip_reader_extract_file_to_heap(&zip, names[i], &n, 0);
            size = (uint32_t)n;
        }
        mz_zip_reader_end(&zip);
    }
    else
        data = read_file(path, &size);
    if (!data || size != NG_CD_BIOS_BYTES)
        return NULL;
    return data; /* little-endian words, as MAME's files */
}

static uint8_t *read_bios(const char *path)
{
    uint32_t size = 0;
    uint8_t *data = NULL;
    const size_t len = strlen(path);
    if (len > 4 && strcmp(path + len - 4, ".zip") == 0)
    {
        mz_zip_archive zip;
        memset(&zip, 0, sizeof(zip));
        if (!mz_zip_reader_init_file(&zip, path, 0))
            return NULL;
        size_t n = 0;
        data = (uint8_t *)mz_zip_reader_extract_file_to_heap(&zip, "uni-bios.rom", &n, 0);
        mz_zip_reader_end(&zip);
        size = (uint32_t)n;
    }
    else
        data = read_file(path, &size);
    if (!data || size != 0x20000)
        return NULL;
    /* the file is in little-endian words already, as MAME's BIOS files are */
    return data;
}

/* --- Output ---------------------------------------------------------------------- */

static uint16_t fb[NG_W * NG_H];

static void dump_ppm(const char *dir, int frame)
{
    char path[4096];
    snprintf(path, sizeof(path), "%s/frame_%05d.ppm", dir, frame);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", NG_W, NG_H);
    for (int i = 0; i < NG_W * NG_H; i++)
    {
        const uint16_t p = fb[i];
        const uint8_t rgb[3] = {(uint8_t)(((p >> 10) & 31) * 255 / 31), (uint8_t)(((p >> 5) & 31) * 255 / 31),
                                (uint8_t)((p & 31) * 255 / 31)};
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
}

static void put16(FILE *f, uint16_t v)
{
    fputc(v & 0xff, f);
    fputc(v >> 8, f);
}

static void put32(FILE *f, uint32_t v)
{
    put16(f, (uint16_t)(v & 0xffff));
    put16(f, (uint16_t)(v >> 16));
}

static void wav_header(FILE *f, uint32_t samples, uint32_t rate)
{
    fwrite("RIFF", 1, 4, f);
    put32(f, 36 + samples * 4);
    fwrite("WAVEfmt ", 1, 8, f);
    put32(f, 16);
    put16(f, 1);
    put16(f, 2);
    put32(f, rate);
    put32(f, rate * 4);
    put16(f, 4);
    put16(f, 16);
    fwrite("data", 1, 4, f);
    put32(f, samples * 4);
}

/* --- Profile --------------------------------------------------------------------------- */

static int profiling;
static uint32_t page_count[4096]; /* 4 KB pages of the 16 MB space */
static uint32_t handler_count[NG_M68K_NHANDLERS];
static uint32_t pc_count[0x400000 / 2]; /* 0x000000-0x2fffff and the BIOS (folded to 0x300000) */

void ng_m68k_profile_hook(unsigned int pc)
{
    if (!profiling)
        return;
    page_count[(pc >> 12) & 0xfff]++;
    const unsigned a = pc & 0xffffff;
    if (a < 0x300000)
        pc_count[a >> 1]++;
    else if (a >= 0xc00000 && a < 0xc20000)
        pc_count[(0x300000 + (a & 0x1ffff)) >> 1]++;
    handler_count[ng_m68k_index[ng_m68k_fetch16(pc)]]++;
}

static const uint32_t *sort_counts;
static int cmp_desc(const void *a, const void *b)
{
    const uint32_t x = sort_counts[*(const int *)a], y = sort_counts[*(const int *)b];
    return x < y ? 1 : x > y ? -1 : 0;
}

static void write_profile(const char *base)
{
    char path[4096];
    static int idx[NG_M68K_NHANDLERS > 4096 ? NG_M68K_NHANDLERS : 4096];
    uint64_t total = 0;
    for (int i = 0; i < 4096; i++)
        total += page_count[i];
    snprintf(path, sizeof(path), "%s.pages", base);
    FILE *f = fopen(path, "w");
    if (f)
    {
        for (int i = 0; i < 4096; i++)
            idx[i] = i;
        sort_counts = page_count;
        qsort(idx, 4096, sizeof(int), cmp_desc);
        for (int i = 0; i < 4096 && page_count[idx[i]]; i++)
            fprintf(f, "%06x %10u %6.2f%%\n", idx[i] << 12, page_count[idx[i]], 100.0 * page_count[idx[i]] / (double)total);
        fclose(f);
    }
    snprintf(path, sizeof(path), "%s.pcs", base);
    f = fopen(path, "w");
    if (f)
    {
        static int pidx[0x400000 / 2];
        int n = 0;
        for (int i = 0; i < 0x400000 / 2; i++)
            if (pc_count[i])
                pidx[n++] = i;
        sort_counts = pc_count;
        qsort(pidx, (size_t)n, sizeof(int), cmp_desc);
        for (int i = 0; i < n && i < 400; i++)
        {
            const unsigned a = (unsigned)pidx[i] << 1;
            fprintf(f, "%06x %10u\n", a >= 0x300000 ? 0xc00000 + (a - 0x300000) : a, pc_count[pidx[i]]);
        }
        fclose(f);
    }
    snprintf(path, sizeof(path), "%s.handlers", base);
    f = fopen(path, "w");
    if (f)
    {
        for (int i = 0; i < NG_M68K_NHANDLERS; i++)
            idx[i] = i;
        sort_counts = handler_count;
        qsort(idx, NG_M68K_NHANDLERS, sizeof(int), cmp_desc);
        for (int i = 0; i < NG_M68K_NHANDLERS && handler_count[idx[i]]; i++)
            fprintf(f, "%s %u\n", ng_m68k_names[idx[i]], handler_count[idx[i]]);
        fclose(f);
    }
}

/* --- Main --------------------------------------------------------------------------------- */

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint32_t frame_hash(void)
{
    mz_ulong c = mz_crc32(MZ_CRC32_INIT, (const unsigned char *)ng.ram, sizeof(ng.ram));
    for (unsigned a = 0, n; a < 0x8800; a += n)
    {
        const uint16_t *w = ng_vram_run(a, &n);
        c = mz_crc32(c, (const unsigned char *)w, n * 2);
    }
    c = mz_crc32(c, (const unsigned char *)ng.pal, NG_PALETTE_WORDS * sizeof(uint16_t));
    c = mz_crc32(c, ng.z80_ram, sizeof(ng.z80_ram));
    c = mz_crc32(c, (const unsigned char *)fb, sizeof(fb));
    return (uint32_t)c;
}

/* --paced: the board's drawing in step with the display, without waiting;
 * checks that each frame calls the hook for rows 0..NG_H-1 in order */
static int paced_next = 0, paced_bad = 0;
static void paced_hook(int row)
{
    if (row != paced_next)
        paced_bad++;
    paced_next = row + 1 == NG_H ? 0 : row + 1;
}

/* --async-draw: the rows handed over as to the board's core1, and drawn
 * only when the core waits for them (before a change, at the frame's end):
 * the pictures must be the same as drawn inline */
static int async_waits = 0, async_hist[17];
static void async_wait(void)
{
    async_waits++;
    {
        /* where: the line (vpos) handed over last */
        const int k = ng_video_next_k() - 1; /* the last handed over */
        const int v = ng_vpos_of(k % NG_LINES);
        async_hist[v / 16 < 17 ? v / 16 : 16]++;
    }
    while (ng_video_pending() > 0)
        ng_video_work(NULL);
}

/* --tick N: as the board's other core, some of the work handed over done
 * as it is handed over (0 .. N-1 pieces, pseudo-random) */
static int tick_max = 0;
static uint32_t tick_seed = 1;
static void tick_draw(void)
{
    tick_seed = tick_seed * 1103515245u + 12345u;
    for (int i = (int)((tick_seed >> 16) % (uint32_t)tick_max); i > 0; i--)
        ng_video_work(NULL);
}

/* --cpager: the sprites' graphics paged in (neogeo/ng_cpager.h), the card
 * played by a model of its time, as hosttest/pagesim.c's: per run of
 * consecutive pages an access time and the bytes at the card's rate; the
 * machine holds while the picture's pages are read; in each frame 60% of
 * its time is the card's for the rest (pop-ins, then the margin's pages).
 * The first 600 frames (the game's start) are counted apart. */
#define CP_FRAME_MS (1000.0 / 60.0)
#define CP_STARTUP 600
typedef struct
{
    const char *name;
    double bytes_per_ms, access_ms;
} cp_card_t;
static const cp_card_t cp_cards[] = {
    {"spi", 2.0 * 1024 * 1024 / 1000, 0.5},
    {"sdio12", 12.0 * 1024 * 1024 / 1000, 0.25},
    {"sdio20", 20.0 * 1024 * 1024 / 1000, 0.2},
};
static struct
{
    const uint8_t *src; /* the whole graphics, as the card holds them */
    cp_card_t card;
    double slack_ms;
    int frame;
    uint32_t page;
    uint32_t *taken; /* a hold's pages */
    /* counted from frame CP_STARTUP on */
    double hold_ms, hold_max_ms, startup_hold_ms, bg_ms;
    uint32_t holds, holds_big, stalls, stalls_small, frames_lost, pages_held, pages_bg, popin_frames;
    uint64_t bytes;
    FILE *popins;
    uint32_t mid_before; /* the frame's first count of video RAM writes during its lines */
} cp;

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* reading pages (sorted), consecutive ones as one run */
static double cp_read_ms(uint32_t *pages, uint32_t n)
{
    qsort(pages, n, sizeof(uint32_t), cmp_u32);
    double ms = 0;
    for (uint32_t i = 0; i < n;)
    {
        uint32_t j = i + 1;
        while (j < n && pages[j] == pages[j - 1] + 1)
            j++;
        ms += cp.card.access_ms + (double)(j - i) * cp.page / cp.card.bytes_per_ms;
        i = j;
    }
    return ms;
}

static int cp_read_one(uint32_t *page)
{
    uint8_t *dst;
    uint32_t ofs, len;
    if (!ng_cpager_take(page, &dst, &ofs, &len))
        return 0;
    memcpy(dst, cp.src + ofs, len);
    ng_cpager_filled(*page);
    return 1;
}

/* the machine held: the picture's pages read */
static void cp_hold(void)
{
    uint32_t n = 0, p;
    while (ng_cpager_urgent() > 0 && n < 4096 && cp_read_one(&p))
        cp.taken[n++] = p;
    const double ms = cp_read_ms(cp.taken, n);
    cp.bytes += (uint64_t)n * cp.page;
    if (cp.frame < CP_STARTUP)
    {
        cp.startup_hold_ms += ms;
        return;
    }
    cp.holds++;
    cp.pages_held += n;
    cp.hold_ms += ms;
    if (ms > cp.hold_max_ms)
        cp.hold_max_ms = ms;
    const int big = n >= 8; /* a scene change, roughly (pagesim: 8 new pages and half the picture's) */
    cp.holds_big += (uint32_t)big;
    if (ms > cp.slack_ms)
    {
        cp.stalls++;
        cp.stalls_small += (uint32_t)!big;
        cp.frames_lost += (uint32_t)((ms - cp.slack_ms) / CP_FRAME_MS) + 1;
    }
}

/* the frame's spare card time: pop-ins, then the margin's pages */
static void cp_background(void)
{
    double budget = CP_FRAME_MS * 0.6;
    uint32_t last = 0xffffffffu, p;
    while (budget > 0 && cp_read_one(&p))
    {
        budget -= (p == last + 1 ? 0 : cp.card.access_ms) + cp.page / cp.card.bytes_per_ms;
        last = p;
        cp.bytes += cp.page;
        if (cp.frame >= CP_STARTUP)
            cp.pages_bg++;
    }
}

/* the game's name from its argument: the folder's name, or the copy's
 * without .NGO */
static void game_name(const char *arg, char *out, size_t n)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%.255s", arg);
    size_t l = strlen(tmp);
    while (l > 1 && tmp[l - 1] == '/')
        tmp[--l] = 0;
    const char *b = strrchr(tmp, '/');
    b = b ? b + 1 : tmp;
    snprintf(out, n, "%.63s", b);
    l = strlen(out);
    if (l > 4 && !strcasecmp(out + l - 4, ".ngo"))
        out[l - 4] = 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: ng_host <set-dir> <frames> [--out DIR] [--dump N] [--wav FILE] [--hash FILE]\n"
                    "       [--start F] [--keys F:MASK] [--hold MASK F G] [--play F] [--reset F] [--power-cycle F] [--stats]\n"
                    "       [--trace FILE] [--profile FILE] [--pcs F] [--no-sound] [--dumpram F] [--video FILE] [--bios FILE]\n"
                    "       [--synth fm|ymfm] [--rate R] [--mask M] [--paced] [--async-draw] [--fetch] [--board-audio]\n"
                    "       [--vstream CACHE_KB,KB_A_FRAME] [--make-ngo FILE] [--right] [--continue N] [--poke A=V]\n"
                    "       [--ramlog FILE N] [--ymlog F G] [--state-hash FILE] [--tick N] [--c-split N] [--z80-hot N]\n"
                    "       [--va-limit N] [--draw-every N] [--live] [--scale N] [--memcard FILE]\n"
                    "       [--mvs NAME] [--neogeo-zip FILE] [--backup FILE] [--backup-poke F:OFS=V] [--dips HEX] [--rtc T]\n"
                    "       [--cpager CACHE_KB,PAGE_KB[,STATIC_KB]] [--card spi|sdio12|sdio20] [--slack MS]\n"
                    "       [--popins FILE]\n"
                    "       [--mame-set NAME] [--mame-parent PATH]\n"
                    "<set-dir> may also be a game's optimized copy, <set>.NGO, a .neo file, or a MAME set\n"
                    "(its zip, or its files in a folder)\n"
                    "with --live, <frames> 0 runs until the window is closed\n");
    exit(2);
}

/* --trace: a set's tiles that came and went since the frame before (the
 * sets are written in the order 2, 1, 0 each frame, see ng.h) */
#define TRACE_TILES (1u << 20) /* up to 128 MB of graphics */
static uint32_t trace_distinct; /* the tiles drawn at least once */
static void trace_delta(FILE *f, int s, const uint32_t *tiles, int n)
{
    static uint8_t *had[NG_TRACE_SETS], *now;
    static uint32_t *prev[NG_TRACE_SETS], *adds, *dels;
    static int nprev[NG_TRACE_SETS], cap[NG_TRACE_SETS], dcap;
    if (!now)
        now = (uint8_t *)calloc(TRACE_TILES, 1);
    if (!had[s])
        had[s] = (uint8_t *)calloc(TRACE_TILES, 1);
    if (dcap < n + nprev[s])
    {
        dcap = (n + nprev[s]) * 2 + 1024;
        adds = (uint32_t *)realloc(adds, sizeof(uint32_t) * (size_t)dcap);
        dels = (uint32_t *)realloc(dels, sizeof(uint32_t) * (size_t)dcap);
    }
    static uint8_t *ever;
    if (!ever)
        ever = (uint8_t *)calloc(TRACE_TILES, 1);
    uint32_t na = 0, nd = 0;
    for (int k = 0; k < n; k++)
    {
        const uint32_t t = tiles[k] & (TRACE_TILES - 1);
        if (s == 0 && !ever[t])
        {
            ever[t] = 1;
            trace_distinct++;
        }
        now[t] = 1;
        if (!had[s][t])
            adds[na++] = t;
    }
    for (int k = 0; k < nprev[s]; k++)
        if (!now[prev[s][k]])
            dels[nd++] = prev[s][k];
    for (int k = 0; k < nprev[s]; k++)
        had[s][prev[s][k]] = 0;
    if (cap[s] < n)
    {
        cap[s] = n * 2 + 1024;
        prev[s] = (uint32_t *)realloc(prev[s], sizeof(uint32_t) * (size_t)cap[s]);
    }
    for (int k = 0; k < n; k++)
    {
        const uint32_t t = tiles[k] & (TRACE_TILES - 1);
        prev[s][k] = t;
        had[s][t] = 1;
        now[t] = 0;
    }
    nprev[s] = n;
    const uint32_t hdr[2] = {na, nd};
    fwrite(hdr, 4, 2, f);
    fwrite(adds, 4, na, f);
    fwrite(dels, 4, nd, f);
}

/* the kind of patch a .neo file of the set needs (ngm_patch_needed()), 0: none */
static int neo_patch_kind(const char *set, uint32_t p_size)
{
    const int g = table_game(set);
    return g >= 0 && p_size >= NGM_PATCH_BYTES && ngm_patch_needed(ng_games[g].mame) ? ng_games[g].mame : 0;
}

static int is_neo(const char *path)
{
    const size_t n = strlen(path);
    return n > 4 && !strcasecmp(path + n - 4, ".neo");
}

/* a MAME set: a zip, or a folder without Darksoft's prom (and not a copy
 * or a .neo) */
static int is_mame(const char *path)
{
    const size_t n = strlen(path);
    struct stat st;
    char p[4096];
    if (n > 4 && !strcasecmp(path + n - 4, ".zip"))
        return 1;
    snprintf(p, sizeof(p), "%s/prom", path);
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode) && stat(p, &st) != 0;
}

/* --make-ngo, and a MAME set before it runs: src's optimized copy into out,
 * made as the board makes it, by ngoTool's converter (tools/ngotool/
 * ngt_convert.h); the set's name into set. set_arg and extra: --mame-set and
 * --mame-parent. 0: failed. */
static int make_copy(const char *src, const char *set_arg, const char *const *extra, int nextra, const char *out,
                     char *set, size_t set_len)
{
    enum { MAX_ENTRY = 64 };
    static ngt_game_t g[MAX_ENTRY];
    const ngt_opts_t o = {set_arg, extra, nextra};
    char err[256], why[256];
    if (!ngt_probe(src, &o, g, MAX_ENTRY, err, sizeof(err)))
    {
        fprintf(stderr, "%s: %s\n", src, err[0] ? err : "not a game");
        return 0;
    }
    if (g[0].form == NGT_MAMEDIR || g[0].form == NGT_ZIP)
    {
        printf("%s: MAME set %s (%s)%s%s, %s %s, from", src, g[0].set,
               g[0].id >= 0 ? (ng_games[g[0].id].mame_count ? "MAME's table" : "not in MAME's table") : "not in the table",
               g[0].title[0] ? ": " : "", g[0].title, g[0].year, g[0].maker);
        for (int i = 0; i < 4; i++)
            if (g[0].where[i][0])
                printf(" %s", g[0].where[i]);
        printf("\n");
    }
    ngo_header_t h;
    const double t0 = now_s();
    const char *e = ngt_make(&g[0], out, NULL, NULL, &h, why, sizeof(why));
    if (e)
    {
        fprintf(stderr, "%s: %s failed: %s\n", out, g[0].set, e);
        return 0;
    }
    printf("%s: %s, %u KB, data CRC %08x, %.2f s\n", out, h.set, h.total >> 10, h.data_crc, now_s() - t0);
    snprintf(set, set_len, "%s", g[0].set);
    return 1;
}

/* --- The Neo Geo CD's disc on the host ---------------------------------------- */

static void *hd_open(const char *path)
{
    return fopen(path, "rb");
}

static uint64_t hd_size(void *f)
{
    struct stat st;
    return fstat(fileno((FILE *)f), &st) == 0 ? (uint64_t)st.st_size : 0;
}

static uint32_t hd_read_at(void *f, uint64_t off, void *dst, uint32_t len)
{
    if (fseeko((FILE *)f, (off_t)off, SEEK_SET) != 0)
        return 0;
    return (uint32_t)fread(dst, 1, len, (FILE *)f);
}

static void hd_close(void *f)
{
    fclose((FILE *)f);
}

static void *hd_alloc(uint32_t n)
{
    return malloc(n);
}

static const ngcd_io_t host_disc_io = {hd_open, hd_size, hd_read_at, hd_close, hd_alloc, free};

/* The loads: runs of frames that read data sectors, apart by less than a
 * second (the drive's seeks and the BIOS's pauses between files). */
#define MAX_LOADS 256
static struct
{
    int first, last;
    uint32_t sectors;
    int closed;
    uint32_t crc[4]; /* a second after it: prg, spr, fix, pcm */
} loads[MAX_LOADS];
static int nloads;
static uint32_t total_sectors;
static const char *save_loads_dir; /* --cd-save-loads */

static void load_frame(int f, uint32_t sectors)
{
    if (!sectors)
    {
        /* a second without reading: the load is over, what it loaded noted */
        if (nloads && !loads[nloads - 1].closed && f - loads[nloads - 1].last >= 60)
        {
            uint32_t *c = loads[nloads - 1].crc;
            ng_cd_pcm_settle();
            c[0] = (uint32_t)mz_crc32(0, (const uint8_t *)ng.cd.mem.prg, NG_CD_PRG_BYTES);
            c[1] = (uint32_t)mz_crc32(0, ng.cd.mem.spr, NG_CD_SPR_BYTES);
            c[2] = (uint32_t)mz_crc32(0, ng.cd.mem.fix, NG_CD_FIX_BYTES);
            c[3] = (uint32_t)mz_crc32(0, ng.cd.mem.pcm, NG_CD_PCM_BYTES);
            loads[nloads - 1].closed = 1;
            if (save_loads_dir)
            {
                char path[4200];
                snprintf(path, sizeof(path), "%s/load%02d_prg.bin", save_loads_dir, nloads - 1);
                FILE *o = fopen(path, "wb");
                if (o)
                {
                    fwrite(ng.cd.mem.prg, 1, NG_CD_PRG_BYTES, o);
                    fclose(o);
                }
                snprintf(path, sizeof(path), "%s/load%02d_spr.bin", save_loads_dir, nloads - 1);
                o = fopen(path, "wb");
                if (o)
                {
                    fwrite(ng.cd.mem.spr, 1, NG_CD_SPR_BYTES, o);
                    fwrite(ng.cd.mem.fix, 1, NG_CD_FIX_BYTES, o);
                    fwrite(ng.cd.mem.pcm, 1, NG_CD_PCM_BYTES, o);
                    fclose(o);
                }
            }
        }
        return;
    }
    total_sectors += sectors;
    if (nloads && f - loads[nloads - 1].last < 60)
    {
        loads[nloads - 1].last = f;
        loads[nloads - 1].sectors += sectors;
        return;
    }
    if (nloads == MAX_LOADS)
        return;
    loads[nloads].first = loads[nloads].last = f;
    loads[nloads].sectors = sectors;
    nloads++;
}

/* the CD audio: runs of frames that played some */
static struct
{
    int first, last;
} cdas[MAX_LOADS];
static int ncdas;

static void cda_frame(int f)
{
    const int16_t *p;
    if (!ng_cd_audio(&p))
        return;
    if (ncdas && f - cdas[ncdas - 1].last <= 1)
    {
        cdas[ncdas - 1].last = f;
        return;
    }
    if (ncdas == MAX_LOADS)
        return;
    cdas[ncdas].first = cdas[ncdas].last = f;
    ncdas++;
}

static void load_report(int frames_run)
{
    ng_cd_pcm_settle();
    printf("CD memory crc: prg %08lx spr %08lx fix %08lx pcm %08lx z80 %08lx\n",
           mz_crc32(0, (const uint8_t *)ng.cd.mem.prg, NG_CD_PRG_BYTES), mz_crc32(0, ng.cd.mem.spr, NG_CD_SPR_BYTES),
           mz_crc32(0, ng.cd.mem.fix, NG_CD_FIX_BYTES), mz_crc32(0, ng.cd.mem.pcm, NG_CD_PCM_BYTES),
           mz_crc32(0, ng.cd.mem.z80, NG_CD_Z80_BYTES));
    printf("CD audio: %d runs\n", ncdas);
    for (int i = 0; i < ncdas; i++)
        printf("  frames %5d-%5d: %6.2f s\n", cdas[i].first, cdas[i].last, (cdas[i].last - cdas[i].first + 1) / 59.19);
    printf("disc: %u data sectors (%u KB) read in %d frames; loads:\n", total_sectors, total_sectors * 2, frames_run);
    for (int i = 0; i < nloads; i++)
    {
        const int n = loads[i].last - loads[i].first + 1;
        printf("  frames %5d-%5d: %5.2f s, %5u sectors (%5u KB, %3.0f KB/s)", loads[i].first, loads[i].last, n / 59.19,
               loads[i].sectors, loads[i].sectors * 2, loads[i].sectors * 2 / (n / 59.19));
        if (loads[i].closed)
            printf(" crc %08x %08x %08x %08x", loads[i].crc[0], loads[i].crc[1], loads[i].crc[2], loads[i].crc[3]);
        printf("\n");
    }
}

int main(int argc, char **argv)
{
    if (argc < 3)
        usage();
    const char *dir = argv[1];
    int frames = atoi(argv[2]);
    int live = 0, live_scale = 3;
    uint32_t cp_cache_kb = 0, cp_page_kb = 0, cp_static_kb = 0;
    const char *cp_card_name = "spi", *popins_path = NULL;
    double cp_slack = 6.0;
    const char *outdir = "hosttest/out", *wav_path = NULL, *hash_path = NULL, *trace_path = NULL;
    const char *state_hash_path = NULL;
    const char *profile_path = NULL, *bios_path = NULL, *memcard_path = NULL;
    const char *cd_bios_path = NULL, *bram_path = NULL, *disc_path = NULL;
    int cd_region = NG_CD_REGION_US;
    const char *mvs_bios = NULL, *neogeo_zip = NULL, *backup_path = NULL, *rtc_arg = NULL;
    unsigned dips = 0;
    int async_draw = 0, fetch = 0;
    uint32_t vs_cache_kb = 0, vs_kb_frame = 0; /* the samples streamed (--vstream) */
    uint32_t c_split = 0, va_limit = 0; /* as a board that cannot hold them all */
    int z80_hot = 32; /* the Z80's hot pages, as the board */
    int dumpram_at = -1, use_ymfm = 0, ymlog_from = -1, ymlog_to = -1, paced = 0, board_audio = 0, draw_every = 0;
    uint32_t rate = 44100;
    unsigned mask = NG_SYNTH_ALL;
    const char *video_path = NULL;
    int continue_every = 0, ramlog_every = 0, npokes = 0, right_bias = 0;
    const char *make_ngo = NULL, *mame_set = NULL, *mame_extra[2];
    int nmame_extra = 0;
    const char *ramlog_path = NULL;
    uint32_t poke_a[8];
    uint8_t poke_v[8];
    int nbpokes = 0, bpoke_f[8];
    uint32_t bpoke_o[8];
    uint8_t bpoke_v[8];
    int dump_every = 0, start_at = -1, play_from = -1, reset_at = -1, power_at = -1, stats = 0, pcs_from = -1, sound = 1;
    int cd_autoplay = 0, cd_autoplay_cycle = 0, cd_autoplay_x1 = 0;
    int nkeys = 0, key_frame[64];
    uint32_t key_mask[64];
    int nholds = 0, hold_from[MAX_HOLDS], hold_to[MAX_HOLDS];
    uint32_t hold_mask[MAX_HOLDS];
    for (int i = 3; i < argc; i++)
    {
        const char *a = argv[i];
        const int more = i + 1 < argc;
        if (!strcmp(a, "--out") && more)
            outdir = argv[++i];
        else if (!strcmp(a, "--dump") && more)
            dump_every = atoi(argv[++i]);
        else if (!strcmp(a, "--wav") && more)
            wav_path = argv[++i];
        else if (!strcmp(a, "--hash") && more)
            hash_path = argv[++i];
        else if (!strcmp(a, "--state-hash") && more)
            state_hash_path = argv[++i]; /* ng_state_crc() per frame, as a board prints it */
        else if (!strcmp(a, "--start") && more)
            start_at = atoi(argv[++i]);
        else if (!strcmp(a, "--keys") && more && nkeys < 64)
        {
            const char *s = argv[++i];
            key_frame[nkeys] = atoi(s);
            const char *c = strchr(s, ':');
            key_mask[nkeys++] = c ? (uint32_t)strtoul(c + 1, NULL, 16) : 0;
        }
        else if (!strcmp(a, "--hold") && i + 3 < argc && nholds < MAX_HOLDS)
        {
            hold_mask[nholds] = (uint32_t)strtoul(argv[++i], NULL, 16);
            hold_from[nholds] = atoi(argv[++i]);
            hold_to[nholds++] = atoi(argv[++i]);
        }
        else if (!strcmp(a, "--play") && more)
            play_from = atoi(argv[++i]);
        else if (!strcmp(a, "--reset") && more)
            reset_at = atoi(argv[++i]);
        else if (!strcmp(a, "--power-cycle") && more)
            power_at = atoi(argv[++i]); /* off and on again at frame F (ng_power_cycle()) */
        else if (!strcmp(a, "--ramlog") && i + 2 < argc)
        {
            ramlog_path = argv[++i];
            ramlog_every = atoi(argv[++i]);
        }
        else if (!strcmp(a, "--poke") && more && npokes < 8)
        {
            char *e;
            poke_a[npokes] = (uint32_t)strtoul(argv[++i], &e, 0);
            poke_v[npokes] = (uint8_t)strtoul(*e == '=' ? e + 1 : "0", NULL, 0);
            npokes++;
        }
        else if (!strcmp(a, "--backup-poke") && more && nbpokes < 8)
        {
            /* F:OFS=V: byte OFS of the backup RAM (as its file holds it) set
             * to V before frame F, as the board sets the UniBIOS's settings */
            unsigned f, o, v;
            if (sscanf(argv[++i], "%u:%i=%i", &f, &o, &v) != 3 || o >= NG_BACKUP_WORDS * 2u)
                usage();
            bpoke_f[nbpokes] = (int)f;
            bpoke_o[nbpokes] = o;
            bpoke_v[nbpokes++] = (uint8_t)v;
        }
        else if (!strcmp(a, "--make-ngo") && more)
            make_ngo = argv[++i];
        else if (!strcmp(a, "--mame-set") && more)
            mame_set = argv[++i];
        else if (!strcmp(a, "--mame-parent") && more && nmame_extra < 2)
            mame_extra[nmame_extra++] = argv[++i];
        else if (!strcmp(a, "--right"))
            right_bias = 1;
        else if (!strcmp(a, "--continue") && more)
            continue_every = atoi(argv[++i]);
        else if (!strcmp(a, "--stats"))
            stats = 1;
        else if (!strcmp(a, "--trace") && more)
            trace_path = argv[++i];
        else if (!strcmp(a, "--profile") && more)
            profile_path = argv[++i];
        else if (!strcmp(a, "--pcs") && more)
            pcs_from = atoi(argv[++i]);
        else if (!strcmp(a, "--ymlog") && i + 2 < argc)
        {
            ymlog_from = atoi(argv[++i]);
            ymlog_to = atoi(argv[++i]);
        }
        else if (!strcmp(a, "--synth") && more)
            use_ymfm = !strcmp(argv[++i], "ymfm");
        else if (!strcmp(a, "--rate") && more)
            rate = (uint32_t)atoi(argv[++i]);
        else if (!strcmp(a, "--mask") && more)
            mask = (unsigned)strtoul(argv[++i], NULL, 16);
        else if (!strcmp(a, "--video") && more)
            video_path = argv[++i];
        else if (!strcmp(a, "--dumpram") && more)
            dumpram_at = atoi(argv[++i]);
        else if (!strcmp(a, "--no-sound"))
            sound = 0;
        else if (!strcmp(a, "--paced"))
            paced = 1;
        else if (!strcmp(a, "--async-draw"))
            async_draw = 1;
        else if (!strcmp(a, "--tick") && more)
            tick_max = atoi(argv[++i]); /* with --async-draw */
        else if (!strcmp(a, "--fetch"))
            fetch = 1; /* the sprites' rows fetched ahead, as the board */
        else if (!strcmp(a, "--c-split") && more)
            c_split = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--z80-hot") && more)
            z80_hot = atoi(argv[++i]); /* the Z80's hot pages (slots), as the board: 0 none */
        else if (!strcmp(a, "--vstream") && more)
        {
            /* the samples through a cache of CACHE_KB, KB_A_FRAME read into
             * it a frame, the sound made a frame after the machine (as the
             * board when they do not fit) */
            if (sscanf(argv[++i], "%u,%u", &vs_cache_kb, &vs_kb_frame) != 2)
                usage();
        }
        else if (!strcmp(a, "--va-limit") && more)
            va_limit = (uint32_t)strtoul(argv[++i], NULL, 0);
        else if (!strcmp(a, "--draw-every") && more)
            draw_every = atoi(argv[++i]); /* as a board behind: only every Nth frame drawn */
        else if (!strcmp(a, "--board-audio"))
            board_audio = 1; /* the board's: 735 samples a frame at 44.1 kHz */
        else if (!strcmp(a, "--live"))
            live = 1;
        else if (!strcmp(a, "--cpager") && more)
        {
            if (sscanf(argv[++i], "%u,%u,%u", &cp_cache_kb, &cp_page_kb, &cp_static_kb) < 2)
                usage();
        }
        else if (!strcmp(a, "--card") && more)
            cp_card_name = argv[++i];
        else if (!strcmp(a, "--slack") && more)
            cp_slack = atof(argv[++i]);
        else if (!strcmp(a, "--popins") && more)
            popins_path = argv[++i];
        else if (!strcmp(a, "--scale") && more)
            live_scale = atoi(argv[++i]);
        else if (!strcmp(a, "--bios") && more)
            bios_path = argv[++i];
        else if (!strcmp(a, "--memcard") && more)
            memcard_path = argv[++i];
        else if (!strcmp(a, "--mvs") && more)
            mvs_bios = argv[++i];
        else if (!strcmp(a, "--neogeo-zip") && more)
            neogeo_zip = argv[++i];
        else if (!strcmp(a, "--backup") && more)
            backup_path = argv[++i];
        else if (!strcmp(a, "--dips") && more)
            dips = (unsigned)strtoul(argv[++i], NULL, 16);
        else if (!strcmp(a, "--rtc") && more)
            rtc_arg = argv[++i];
        else if (!strcmp(a, "--cd-bios") && more)
            cd_bios_path = argv[++i];
        else if (!strcmp(a, "--bram") && more)
            bram_path = argv[++i];
        else if (!strcmp(a, "--disc") && more)
            disc_path = argv[++i];
        else if (!strcmp(a, "--cd-save-loads") && more)
            save_loads_dir = argv[++i];
        else if (!strcmp(a, "--cd-autoplay"))
            cd_autoplay = 1;
        else if (!strcmp(a, "--cd-autoplay-cycle"))
            cd_autoplay_cycle = 1;
        else if (!strcmp(a, "--cd-autoplay-x1"))
            cd_autoplay_x1 = 1;
        else if (!strcmp(a, "--cd-speed") && more)
            ng_cd_set_load_speed((unsigned)atoi(argv[++i]));
        else if (!strcmp(a, "--cd-region") && more)
        {
            const char *r = argv[++i];
            cd_region = !strcmp(r, "jp") ? NG_CD_REGION_JP : !strcmp(r, "eu") ? NG_CD_REGION_EU : NG_CD_REGION_US;
        }
        else
            usage();
    }
    /* the Neo Geo CD */
    const int cd_mode = !strcmp(dir, "cd");
    static ng_cd_t cdm;
    static uint8_t bram[NG_CD_BRAM_BYTES];
    int bram_new = 0;
    if (cd_mode)
    {
        uint8_t *cb = cd_bios_path ? read_cd_bios(cd_bios_path) : NULL;
        if (!cb || ng_cd_bios_kind((const uint16_t *)cb) == NG_CD_BIOS_UNKNOWN)
        {
            fprintf(stderr, "--cd-bios: no CD BIOS of a known kind (512 KB)\n");
            return 1;
        }
        static const char *const kinds[] = {"?", "front loader", "top loader", "CDZ", "UniBIOS CD"};
        const int kind = ng_cd_bios_kind((const uint16_t *)cb);
        cdm.bios = (const uint16_t *)cb;
        cdm.prg = (uint16_t *)malloc(NG_CD_PRG_BYTES);
        cdm.spr = (uint8_t *)malloc(NG_CD_SPR_BYTES);
        cdm.pcm = (uint8_t *)malloc(NG_CD_PCM_BYTES);
        cdm.z80 = (uint8_t *)malloc(NG_CD_Z80_BYTES);
        cdm.fix = (uint8_t *)malloc(NG_CD_FIX_BYTES);
        cdm.sectors = (uint8_t *)malloc(NG_CD_SECTOR_BUF_BYTES);
        cdm.audio = (int16_t *)malloc(NG_CD_AUDIO_BYTES);
        cdm.data = (uint8_t *)malloc(NG_CD_DATA_BYTES);
        cdm.bram = bram;
        cdm.region = cd_region;
        cdm.disc = NULL;
        if (disc_path)
        {
            if (!ngcd_disc_open(disc_path, &host_disc_io))
                return 1;
            cdm.disc = ngcd_disc();
        }
        FILE *bf = bram_path ? fopen(bram_path, "rb") : NULL;
        if (!bf || fread(bram, 1, sizeof(bram), bf) != sizeof(bram))
        {
            ng_cd_bram_new(bram, kind, cd_region);
            bram_new = 1;
        }
        if (bf)
            fclose(bf);
        printf("Neo Geo CD: %s BIOS, region %s, %s, backup RAM %s\n", kinds[kind],
               cd_region == NG_CD_REGION_JP ? "jp" : cd_region == NG_CD_REGION_EU ? "eu" : "us",
               disc_path ? disc_path : "no disc", bram_new ? "new" : bram_path);
        ngcd_disc_print();
    }

    /* a MAME set: made into its optimized copy, which then runs */
    static char mame_ngo[4096];
    if (is_mame(dir))
    {
        char set[16];
        if (make_ngo)
            return make_copy(dir, mame_set, mame_extra, nmame_extra, make_ngo, set, sizeof(set)) ? 0 : 1;
        mkdir(outdir, 0755);
        snprintf(mame_ngo, sizeof(mame_ngo), "%s/mame.NGO", outdir);
        if (!make_copy(dir, mame_set, mame_extra, nmame_extra, mame_ngo, set, sizeof(set)))
            return 1;
        /* the BIOS (and neogeo.zip) beside the zip or the folder, not the copy */
        static char bios_dir[4096], bios_at[4096 + 32], zip_at[4096 + 32];
        snprintf(bios_dir, sizeof(bios_dir), "%s", dir);
        size_t bl = strlen(bios_dir);
        while (bl > 1 && bios_dir[bl - 1] == '/')
            bios_dir[--bl] = 0;
        char *slash = strrchr(bios_dir, '/');
        if (slash)
            *slash = 0;
        else
            strcpy(bios_dir, ".");
        struct stat bst;
        if (!bios_path)
        {
            snprintf(bios_at, sizeof(bios_at), "%s/uni-bios-40.zip", bios_dir);
            if (stat(bios_at, &bst) != 0)
                snprintf(bios_at, sizeof(bios_at), "%s/uni-bios.rom", bios_dir);
            bios_path = bios_at;
        }
        if (!neogeo_zip)
        {
            snprintf(zip_at, sizeof(zip_at), "%s/neogeo.zip", bios_dir);
            neogeo_zip = zip_at;
        }
        dir = mame_ngo;
    }
    else if (make_ngo)
    {
        char set[16];
        return make_copy(dir, NULL, NULL, 0, make_ngo, set, sizeof(set)) ? 0 : 1;
    }
    /* an optimized copy or a .neo file instead of a folder: the BIOS as for
     * a folder beside it */
    const char *ngo_path = NULL, *neo_path = NULL;
    static char ngo_dir[2048];
    {
        const size_t dl = strlen(dir);
        if (dl > 4 && (!strcasecmp(dir + dl - 4, ".ngo") || !strcasecmp(dir + dl - 4, ".neo")))
        {
            if (is_neo(dir))
                neo_path = dir;
            else
                ngo_path = dir;
            snprintf(ngo_dir, sizeof(ngo_dir), "%s", dir);
            char *slash = strrchr(ngo_dir, '/');
            if (slash)
                *slash = 0;
            else
                strcpy(ngo_dir, ".");
            dir = ngo_dir;
        }
    }

    /* the data */
    ng_rom_t rom;
    memset(&rom, 0, sizeof(rom));
    char path[4096];
    uint8_t *bios = NULL;
    if (cd_mode)
        goto cd_data; /* the CD's memory is set up above */
    if (bios_path)
        bios = read_bios(bios_path);
    else
    {
        snprintf(path, sizeof(path), "%s/../uni-bios-40.zip", dir);
        bios = read_bios(path);
        if (!bios)
        {
            snprintf(path, sizeof(path), "%s/../uni-bios.rom", dir);
            bios = read_bios(path);
        }
    }
    if (!bios)
    {
        fprintf(stderr, "no UniBIOS (uni-bios.rom, 128 KB) found\n");
        return 1;
    }
    rom.bios = (const uint16_t *)bios;
    if (mvs_bios)
    {
        /* the MVS: its BIOS, fix tiles and Z80 program from neogeo.zip */
        static char zip_path[4096];
        if (!neogeo_zip)
        {
            snprintf(zip_path, sizeof(zip_path), "%s/../neogeo.zip", dir);
            neogeo_zip = zip_path;
        }
        mz_zip_archive zip;
        memset(&zip, 0, sizeof(zip));
        if (!mz_zip_reader_init_file(&zip, neogeo_zip, 0))
        {
            fprintf(stderr, "%s: cannot open\n", neogeo_zip);
            return 1;
        }
        size_t n_bios = 0, n_sfix = 0, n_sm1 = 0;
        uint8_t *mb = NULL;
        if (strcmp(mvs_bios, "uni") != 0)
            mb = (uint8_t *)mz_zip_reader_extract_file_to_heap(&zip, mvs_bios, &n_bios, 0);
        uint8_t *sfix = (uint8_t *)mz_zip_reader_extract_file_to_heap(&zip, "sfix.sfix", &n_sfix, 0);
        uint8_t *sm1 = (uint8_t *)mz_zip_reader_extract_file_to_heap(&zip, "sm1.sm1", &n_sm1, 0);
        mz_zip_reader_end(&zip);
        if ((strcmp(mvs_bios, "uni") != 0 && (!mb || n_bios < 0x20000)) || !sfix || n_sfix != 0x20000 || !sm1 ||
            n_sm1 < 0x8000)
        {
            fprintf(stderr, "%s: no %s (128 KB or more), sfix.sfix (128 KB) and sm1.sm1\n", neogeo_zip, mvs_bios);
            return 1;
        }
        if (mb)
        {
            free(bios);
            bios = mb;
            rom.bios = (const uint16_t *)mb; /* its first 128 KB (the map's) */
        }
        ng_s_pack(sfix, 0x20000);
        rom.sfix = sfix;
        rom.sm1 = sm1;
        rom.mvs = 1;
        printf("MVS: BIOS %s, sfix.sfix and sm1.sm1 from %s\n", strcmp(mvs_bios, "uni") ? mvs_bios : "UniBIOS",
               neogeo_zip);
    }
    if (ngo_path)
    {
        uint32_t n = 0;
        uint8_t *f = read_file(ngo_path, &n);
        const ngo_header_t *h = (const ngo_header_t *)f;
        if (!f || n < NGO_HEADER || !ngo_check(h) || h->total != n)
        {
            fprintf(stderr, "%s: not a whole optimized copy (layout %u)\n", ngo_path, NGO_LAYOUT);
            return 1;
        }
        const uint32_t crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, f + NGO_HEADER, n - NGO_HEADER);
        printf("%s: %s, data CRC %08x (%s)\n", ngo_path, h->set, crc, crc == h->data_crc ? "as written" : "DIFFERS");
        set_cartridge(h->set, &rom);
        rom.p = (const uint16_t *)(f + h->ofs[NGO_P]);
        rom.p_size = h->size[NGO_P];
        rom.m1 = f + h->ofs[NGO_M1];
        rom.m1_size = h->size[NGO_M1];
        rom.s = f + h->ofs[NGO_S];
        rom.s_size = h->size[NGO_S];
        rom.c = f + h->ofs[NGO_C];
        rom.c_size = h->size[NGO_C];
        rom.va = f + h->ofs[NGO_VA];
        rom.va_size = h->size[NGO_VA];
        rom.vb = h->size[NGO_VB] ? f + h->ofs[NGO_VB] : NULL;
        rom.vb_size = h->size[NGO_VB];
        /* already in the drawing's form */
    }
    else if (neo_path)
    {
        uint32_t n = 0;
        uint8_t *f = read_file(neo_path, &n);
        neo_info_t neo;
        if (!f || n < NEO_HEADER || !neo_parse(f, n, &neo))
        {
            fprintf(stderr, "%s: not a cartridge's .neo file\n", neo_path);
            return 1;
        }
        printf("%s: %s, %u, NGH %x\n", neo_path, neo.name, neo.year, neo.ngh);
        char set[16], file[256];
        path_name(neo_path, file, sizeof(file));
        neo_set_name(file, set, sizeof(set));
        set_cartridge(set, &rom);
        if (neo_patch_kind(set, neo.size[NGO_P]))
            ngm_patch_program(neo_patch_kind(set, neo.size[NGO_P]), f + neo.ofs[NGO_P]);
        rom.p = (const uint16_t *)(f + neo.ofs[NGO_P]);
        rom.p_size = neo.size[NGO_P];
        rom.m1 = f + neo.ofs[NGO_M1];
        rom.m1_size = neo.size[NGO_M1];
        rom.s = f + neo.ofs[NGO_S];
        rom.s_size = neo.size[NGO_S];
        ng_s_pack(f + neo.ofs[NGO_S], rom.s_size);
        rom.c = f + neo.ofs[NGO_C];
        rom.c_size = neo.size[NGO_C];
        neo_c_order(f + neo.ofs[NGO_C], rom.c_size);
        ng_c_pack(f + neo.ofs[NGO_C], rom.c_size);
        rom.va = neo.size[NGO_VA] ? f + neo.ofs[NGO_VA] : NULL;
        rom.va_size = neo.size[NGO_VA];
        rom.vb = neo.size[NGO_VB] ? f + neo.ofs[NGO_VB] : NULL;
        rom.vb_size = neo.size[NGO_VB];
    }
    else
    {
        char set[256];
        path_name(dir, set, sizeof(set));
        set_cartridge(set, &rom);
        rom.p = (const uint16_t *)read_in(dir, "prom", &rom.p_size);
        uint32_t p1_size = 0;
        uint8_t *p1 = read_in(dir, NGO_PROM1, &p1_size);
        if (rom.p && p1 && p1_size)
        {
            /* the program's rest (Darksoft's SMA and PVC games), after prom */
            uint8_t *p = (uint8_t *)realloc((void *)rom.p, rom.p_size + p1_size);
            memcpy(p + rom.p_size, p1, p1_size);
            rom.p = (const uint16_t *)p;
            rom.p_size += p1_size;
        }
        free(p1);
        rom.c = read_in(dir, "crom0", &rom.c_size);
        if (rom.c)
            ng_c_pack((uint8_t *)rom.c, rom.c_size);
        rom.s = read_in(dir, "srom", &rom.s_size);
        if (rom.s)
            ng_s_pack((uint8_t *)rom.s, rom.s_size);
        rom.m1 = read_in(dir, "m1rom", &rom.m1_size);
        rom.va = read_in(dir, "vroma0", &rom.va_size);
        rom.vb = read_in(dir, "vromb0", &rom.vb_size);
        if (rom.va)
        {
            uint32_t size[NGO_REGIONS] = {0};
            size[NGO_VA] = rom.va_size;
            size[NGO_VB] = rom.vb ? rom.vb_size : 0;
            ngo_romset_t own;
            if (darksoft_split(dir, size, &own))
            {
                rom.vb = rom.va + size[NGO_VA];
                rom.vb_size = size[NGO_VB];
                rom.va_size = size[NGO_VA];
            }
            if (own.name[0])
                printf("%s: romset.xml: %s, %s %s\n", dir, own.title, own.year, own.maker);
        }
    }
    if (!rom.p || !rom.c || !rom.s || !rom.m1 || !rom.va)
    {
        fprintf(stderr, "%s: not a Darksoft folder (prom, crom0, srom, m1rom, vroma0)\n", dir);
        return 1;
    }
cd_data:
    if (c_split && c_split < rom.c_size)
    {
        /* the graphics in two parts, the second elsewhere */
        uint8_t *hi = (uint8_t *)malloc(rom.c_size - c_split);
        memcpy(hi, rom.c + c_split, rom.c_size - c_split);
        memset((uint8_t *)rom.c + c_split, 0xa5, rom.c_size - c_split); /* not read */
        rom.c_hi = hi;
        rom.c_split = c_split;
        printf("graphics: %u KB, then %u KB elsewhere\n", c_split >> 10, (rom.c_size - c_split) >> 10);
    }
    uint8_t *cp_mem = NULL;
    void *cp_tables = NULL;
    uint32_t cp_split = 0, cp_shift = 0, cp_slots = 0;
    if (cp_cache_kb)
    {
        /* the graphics paged: the first STATIC_KB stay, the rest through a
         * cache of CACHE_KB filled from a copy of them (the card) */
        while ((1u << cp_shift) < cp_page_kb * 1024u)
            cp_shift++;
        cp.page = 1u << cp_shift;
        cp_split = (cp_static_kb * 1024u) & ~(cp.page - 1);
        if (cp_shift < 11 || cp_shift > 16 || (1u << cp_shift) != cp_page_kb * 1024u || cp_split >= rom.c_size ||
            c_split)
        {
            fprintf(stderr, "--cpager: a page of 2-64 KB (a power of two), less static than the graphics, no "
                            "--c-split\n");
            return 2;
        }
        int k = -1;
        for (int j = 0; j < (int)(sizeof(cp_cards) / sizeof(cp_cards[0])); j++)
            if (!strcmp(cp_card_name, cp_cards[j].name))
                k = j;
        if (k < 0)
            usage();
        cp.card = cp_cards[k];
        const double fill = 16.0 * 1024 * 1024 / 1000; /* into PSRAM, as pagesim's */
        if (cp.card.bytes_per_ms > fill)
            cp.card.bytes_per_ms = fill;
        cp.slack_ms = cp_slack;
        uint8_t *src = (uint8_t *)malloc(rom.c_size);
        memcpy(src, rom.c, rom.c_size);
        cp.src = src;
        memset((uint8_t *)rom.c + cp_split, 0xa5, rom.c_size - cp_split); /* not read: the pager's */
        cp_slots = cp_cache_kb * 1024u / cp.page;
        cp_mem = (uint8_t *)malloc((size_t)cp_slots << cp_shift);
        memset(cp_mem, 0x5a, (size_t)cp_slots << cp_shift);
        cp_tables = malloc(ng_cpager_table_bytes(rom.c_size, cp_split, cp_shift, cp_slots));
        cp.taken = (uint32_t *)malloc(4096 * sizeof(uint32_t));
        rom.c_hi = cp_mem;
        rom.c_split = cp_split;
        if (popins_path)
            cp.popins = fopen(popins_path, "w");
        printf("graphics paged: %u KB static, %u KB in pages of %u KB through a cache of %u KB; card %s, slack %.1f "
               "ms\n",
               cp_split >> 10, (rom.c_size - cp_split) >> 10, cp.page >> 10, cp_slots * (cp.page >> 10),
               cp.card.name, cp.slack_ms);
    }
    if (va_limit && va_limit < rom.va_size)
    {
        printf("samples A: %u KB of %u KB\n", va_limit >> 10, rom.va_size >> 10);
        rom.va_size = va_limit;
    }
    printf("%s: P %u KB, C %u KB, S %u KB, M1 %u KB, V-A %u KB, V-B %u KB\n", dir, rom.p_size >> 10, rom.c_size >> 10,
           rom.s_size >> 10, rom.m1_size >> 10, rom.va_size >> 10, rom.vb ? rom.vb_size >> 10 : 0);

    ng_init();
    ng_set_framebuffer(fb, NG_W);
    if (paced)
        ng_set_row_hook(paced_hook);
    if (async_draw)
        ng_set_draw_async(async_wait);
    if (async_draw && tick_max > 0)
        ng_set_draw_tick(tick_draw);
    static uint16_t vram_cold[NG_VRAM_COLD];
    ng_set_vram_cold(vram_cold);
    static uint16_t palette_ram[NG_PALETTE_WORDS];
    ng_set_palette_ram(palette_ram);
    static uint8_t memcard[NG_MEMCARD_BYTES];
    int memcard_frames = 0, memcard_first = -1, memcard_last = -1, memcard_new = 0;
    if (memcard_path)
    {
        FILE *mf = fopen(memcard_path, "rb");
        const size_t got = mf ? fread(memcard, 1, sizeof(memcard), mf) : 0;
        if (mf)
            fclose(mf);
        if (mf && got != sizeof(memcard))
        {
            fprintf(stderr, "%s: not a 2 KB memory card\n", memcard_path);
            return 2;
        }
        if (!mf)
            ng_memcard_format(memcard);
        memcard_new = !mf;
        printf("memory card: %s\n", mf ? memcard_path : "new, formatted");
        ng_set_memcard(memcard);
    }
    if (cp_mem)
    {
        ng_cpager_init(rom.c_size, cp_split, cp_shift, cp_mem, cp_slots, cp_tables);
        ng_cpager_set_hold(cp_hold);
        if (!ng_cpager_active)
        {
            fprintf(stderr, "--cpager: the pager did not start\n");
            return 2;
        }
    }
    /* the MVS's backup RAM, DIP switches and calendar */
    static uint16_t backup[NG_BACKUP_WORDS];
    int backup_frames = 0, backup_first = -1, backup_last = -1, backup_new = 0;
    int backup_game_frames = 0, backup_game_first = -1, backup_game_last = -1;
    /* ng_backup_sectors() checked: a copy of the backup RAM every second, its
     * changed sectors against the ones marked (the board writes those) */
    static uint16_t backup_seen[NG_BACKUP_WORDS];
    uint32_t backup_marked[NG_BACKUP_SECTORS / 32] = {0};
    unsigned backup_saves = 0, backup_sectors_saved = 0, backup_missed = 0;
    uint32_t watchdog_seen = 0;
    if (rom.mvs)
    {
        if (backup_path)
        {
            FILE *bf = fopen(backup_path, "rb");
            const size_t got = bf ? fread(backup, 1, sizeof(backup), bf) : 0;
            if (bf)
                fclose(bf);
            if (bf && got != sizeof(backup))
            {
                fprintf(stderr, "%s: not a 64 KB backup RAM\n", backup_path);
                return 2;
            }
            backup_new = !bf;
            printf("backup RAM: %s\n", bf ? backup_path : "new, cleared");
        }
        ng_set_backup_ram(backup);
        memcpy(backup_seen, backup, sizeof(backup));
        ng_set_dips(dips);
        int y = 2026, mo = 1, d = 1, h = 12, mi = 0, s = 0, wd = 4;
        if (rtc_arg && !strcmp(rtc_arg, "now"))
        {
            const time_t t = time(NULL);
            const struct tm *tm = localtime(&t);
            y = tm->tm_year + 1900, mo = tm->tm_mon + 1, d = tm->tm_mday;
            h = tm->tm_hour, mi = tm->tm_min, s = tm->tm_sec, wd = tm->tm_wday;
        }
        else if (rtc_arg)
        {
            if (sscanf(rtc_arg, "%4d%2d%2d%2d%2d%2d", &y, &mo, &d, &h, &mi, &s) != 6)
                usage();
            struct tm tm;
            memset(&tm, 0, sizeof(tm));
            tm.tm_year = y - 1900, tm.tm_mon = mo - 1, tm.tm_mday = d, tm.tm_hour = 12;
            mktime(&tm);
            wd = tm.tm_wday;
        }
        ng_rtc_set_time(y, mo, d, wd, h, mi, s);
        printf("MVS: DIP switches on %02x, the calendar from %04d-%02d-%02d %02d:%02d:%02d\n", dips, y, mo, d, h,
               mi, s);
    }
    if (rom.fix_bank)
        printf("fix layer: banked (%s)\n", rom.fix_bank == NG_FIX_BANK_GAROU ? "Garou's" : "KOF 2000's");
    if (rom.prot)
    {
        static const char *const prot_name[] = {"", "PRO-CT0", "SMA (KOF '99)", "SMA (Garou)", "SMA (Garou, AES)",
                                                "SMA (Metal Slug 3)", "SMA (Metal Slug 3, earlier)",
                                                "SMA (KOF 2000)", "PVC"};
        printf("protection: %s\n", prot_name[rom.prot]);
        if (rom.prot == NG_PROT_PVC)
            rom.cart_ram = (uint16_t *)calloc(NG_CART_RAM_WORDS, sizeof(uint16_t));
    }
    if (cd_mode ? !ng_start_cd(&cdm) : !ng_start(&rom))
    {
        fprintf(stderr, cd_mode ? "the CD machine did not start\n" : "the data does not make a cartridge\n");
        return 1;
    }
    if (cd_mode)
        rom = ng.rom; /* the CD's RAM, for the sound and the outputs */
    int bram_frames = 0;
    if (fetch && !ng_set_sprite_fetch(malloc(ng_sprite_fetch_bytes()), ng_sprite_fetch_bytes()))
    {
        fprintf(stderr, "the sprite fetch could not be set\n");
        return 1;
    }
    if (z80_hot > 0 && ng_z80_hot_bytes(z80_hot))
        ng_set_z80_hot(malloc(ng_z80_hot_bytes(z80_hot)), z80_hot);
    if (use_ymfm)
        vs_cache_kb = 0;
    if (use_ymfm)
    {
        ng_ymfm_start(rom.va, rom.va_size, rom.vb, rom.vb_size, mask);
        rate = NG_FM_RATE;
    }
    else if (vs_cache_kb)
    {
        /* the cache, its first blocks (A's, then B's) loaded */
        const uint32_t vb_own = rom.vb && rom.vb != rom.va ? rom.vb_size : 0;
        const uint32_t va_bl = rom.va_size >> NG_VBLK_SHIFT, blocks = va_bl + (vb_own >> NG_VBLK_SHIFT);
        const uint32_t slots = vs_cache_kb * 1024 / NG_VBLK;
        uint8_t *mem = (uint8_t *)malloc((size_t)slots * NG_VBLK);
        uint32_t pre = 0;
        for (; pre < slots && pre < blocks; pre++)
            memcpy(mem + (size_t)pre * NG_VBLK,
                   pre < va_bl ? rom.va + (size_t)pre * NG_VBLK : rom.vb + (size_t)(pre - va_bl) * NG_VBLK, NG_VBLK);
        ng_vcache_init(rom.va_size, vb_own, mem, slots, pre,
                       malloc(ng_vcache_table_bytes(rom.va_size, vb_own, slots)));
        ng_synth_start(NULL, rom.va_size, NULL, vb_own, rate);
        ng_synth_mask(mask);
        printf("samples streamed: %u KB cache over %u KB, %u KB a frame\n", vs_cache_kb, blocks * 4, vs_kb_frame);
    }
    else
    {
        ng_synth_start(rom.va, rom.va_size, rom.vb, rom.vb_size, rate);
        ng_synth_mask(mask);
    }
    /* --vstream: the last frame's log, played a frame late */
    static uint32_t vs_entries[2][4096];
    ng_ym_log_t vs_prev = {NULL, 0, 0};
    int vs_cur = 0;
    if (trace_path)
        ng_trace_tiles(1);
    FILE *trace = trace_path ? fopen(trace_path, "wb") : NULL;
    if (trace)
    {
        const uint32_t hdr[3] = {0x3254474eu /* "NGT2" */, rom.c_size, NG_TRACE_MARGIN_PX};
        fwrite(hdr, 4, 3, trace);
    }
    if (dump_every)
        mkdir(outdir, 0755); /* first: the other files may go into it */
    FILE *hash = hash_path ? fopen(hash_path, "w") : NULL;
    FILE *state_hash = state_hash_path ? fopen(state_hash_path, "w") : NULL;
    FILE *wav = wav_path ? fopen(wav_path, "wb") : NULL;
    FILE *video = video_path ? fopen(video_path, "wb") : NULL;
    if ((hash_path && !hash) || (state_hash_path && !state_hash) || (wav_path && !wav) || (video_path && !video))
    {
        perror("an output file");
        return 1;
    }
    if (wav)
        wav_header(wav, 0, rate);
    profiling = profile_path != NULL;

    static int16_t audio[2 * 2048];
    uint32_t wav_samples = 0;
    uint64_t tiles_sum = 0, pages4_sum = 0, pages32_sum = 0;
    uint32_t tiles_max = 0, pages4_max = 0, pages32_max = 0;
    uint32_t mid_last_v = 0, mid_last_p = 0, mid_max = 0, mid_max_play = 0, mid_hist[65] = {0};
    double t_core = 0, t_synth = 0;
    uint64_t synth_samples = 0;
    ng_stats_t last = *ng_stats();
#ifdef HOST_SDL
    static uint32_t live_px[NG_W * NG_H];
    if (live)
    {
        char name[64];
        game_name(dir, name, sizeof(name));
        /* the frame period: NG_FRAME_CYCLES of the 68000 at 12 MHz, 16,896 us
         * (59.185 Hz) */
        if (!hsdl_init(NG_W, NG_H, live_scale, sound ? rate : 0, NG_FRAME_CYCLES / 12, name))
            return 1;
        if (frames <= 0)
            frames = 0x7fffffff; /* until the window is closed */
    }
#else
    if (live)
    {
        fprintf(stderr, "this ng_host was built without SDL2: install libsdl2-dev and rerun hosttest/build.sh\n");
        return 2;
    }
#endif
    int frames_run = 0;
    for (int f = 0; f < frames; f++)
    {
        uint32_t in = 0;
#ifdef HOST_SDL
        if (live)
        {
            /* the window's events; while paused, wait here (N runs a frame) */
            int quit = 0;
            for (;;)
            {
                int ev = 0;
                uint32_t pad2 = 0;
                const uint32_t pad1 = hsdl_poll(&ev, &pad2);
                if (ev & HSDL_EV_QUIT)
                {
                    quit = 1;
                    break;
                }
                if (ev & HSDL_EV_RESET)
                    ng_reset();
                if ((ev & HSDL_EV_DUMP) && f > 0)
                {
                    mkdir(outdir, 0755);
                    dump_ppm(outdir, f - 1);
                    printf("LIVE: saved %s/frame_%05d.ppm\n", outdir, f - 1);
                }
                hsdl_status(f);
                in = (pad1 & 0xff) | (pad1 & HSDL_START ? NG_IN_START1 : 0) | (pad1 & HSDL_SELECT ? NG_IN_SELECT1 : 0) |
                     NG_IN_P2(pad2 & 0xff) | (pad2 & HSDL_START ? NG_IN_START2 : 0) |
                     (pad2 & HSDL_SELECT ? NG_IN_SELECT2 : 0);
                if (rom.mvs) /* Select: the coins */
                    in |= (pad1 & HSDL_SELECT ? NG_IN_COIN1 : 0) | (pad2 & HSDL_SELECT ? NG_IN_COIN2 : 0) |
                          (pad1 & HSDL_TEST ? NG_IN_TEST : 0) | (pad1 & HSDL_SERVICE ? NG_IN_SERVICE : 0);
                if (!hsdl_paused() || (ev & HSDL_EV_STEP))
                    break;
                hsdl_idle();
            }
            if (quit)
                break;
        }
        int live_n = 0; /* this frame's samples */
#endif
        if (start_at >= 0 && f >= start_at && f < start_at + 6)
            in |= NG_IN_START1;
        for (int k = 0; k < nkeys; k++)
            if (f >= key_frame[k] && f < key_frame[k] + 6)
                in |= key_mask[k];
        for (int k = 0; k < nholds; k++)
            if (f >= hold_from[k] && f <= hold_to[k])
                in |= hold_mask[k];
        if (play_from >= 0 && f >= play_from)
        {
            const int p = f - play_from;
            if (right_bias)
                in |= ((p / 90) % 4 == 3) ? NG_IN_LEFT : NG_IN_RIGHT;
            else
                in |= ((p / 90) & 1) ? NG_IN_RIGHT : NG_IN_LEFT;
            if ((p % 240) < 30)
                in |= NG_IN_UP;
            if ((p % 12) < 3)
                in |= NG_IN_A;
            if ((p % 50) < 4)
                in |= NG_IN_B;
            if ((p % 400) < 4)
                in |= NG_IN_C;
            if (continue_every > 0 && p % continue_every >= continue_every - 6)
                in |= NG_IN_START1;
        }
        if (cd_autoplay)
        {
            int g = f;
            if (f == 9000 || (cd_autoplay_cycle && f > 9000 && f % 9000 == 0))
            {
                if (!cd_autoplay_x1)
                    ng_cd_set_load_speed(2);
                ng_power_cycle();
            }
            if (f >= 9000)
                g = cd_autoplay_cycle ? f % 9000 : f - 9000;
            if (g >= 1500 && g < 4500 && g % 150 < 6)
                in |= NG_IN_START1;
            if (g >= 1500)
            {
                const int p = g - 1500;
                in |= ((p / 90) & 1) ? NG_IN_RIGHT : NG_IN_LEFT;
                if ((p % 240) < 30)
                    in |= NG_IN_UP;
                if ((p % 12) < 3)
                    in |= NG_IN_A;
                if ((p % 50) < 4)
                    in |= NG_IN_B;
                if ((p % 400) < 4)
                    in |= NG_IN_C;
            }
        }
        for (int k = 0; k < nbpokes; k++)
            if (f == bpoke_f[k] && rom.mvs)
                ((uint8_t *)backup)[bpoke_o[k]] = bpoke_v[k];
        if (f == reset_at)
            ng_reset();
        if (f == power_at)
            ng_power_cycle();
        if (draw_every > 1)
            ng_set_draw(f % draw_every == 0);
        if (play_from >= 0 && f >= play_from)
            for (int k = 0; k < npokes; k++)
            {
                const uint32_t o = (poke_a[k] - 0x100000u) & 0xffffu;
                uint16_t *w = &ng.ram[o >> 1];
                *w = (o & 1) ? (uint16_t)((*w & 0xff00u) | poke_v[k]) : (uint16_t)((*w & 0x00ffu) | (poke_v[k] << 8));
            }
        const double t0 = now_s();
        cp.frame = f;
        cp.mid_before = ng_stats()->vram_writes_mid;
        ng_run_frame(in);
        frames_run = f + 1;
        if (cd_mode && ng_memcard_written())
            bram_frames++;
        if (cd_mode)
        {
            load_frame(f, ngcd_disc_data_sectors());
            cda_frame(f);
        }
        if (memcard_path && ng_memcard_written())
        {
            memcard_frames++;
            if (memcard_first < 0)
                memcard_first = f;
            memcard_last = f;
        }
        if (rom.mvs && ng_stats()->watchdog_resets != watchdog_seen)
        {
            watchdog_seen = ng_stats()->watchdog_resets;
            printf("frame %d: the watchdog reset the machine\n", f);
        }
        const int bw = rom.mvs ? ng_backup_written() : 0;
        if (bw)
        {
            backup_frames++;
            if (backup_first < 0)
                backup_first = f;
            backup_last = f;
        }
        if (bw & NG_BACKUP_GAME)
        {
            backup_game_frames++;
            if (backup_game_first < 0)
                backup_game_first = f;
            backup_game_last = f;
        }
        if (rom.mvs)
        {
            ng_backup_sectors(backup_marked);
            if (f % 60 == 59)
            {
                unsigned marked = 0;
                for (unsigned sct = 0; sct < NG_BACKUP_SECTORS; sct++)
                {
                    const int m = (backup_marked[sct / 32] >> (sct % 32)) & 1;
                    marked += m;
                    if (!m && memcmp(&backup[sct * 256], &backup_seen[sct * 256], 512))
                        backup_missed++;
                }
                if (marked)
                {
                    backup_saves++;
                    backup_sectors_saved += marked;
                }
                memcpy(backup_seen, backup, sizeof(backup));
                memset(backup_marked, 0, sizeof(backup_marked));
            }
        }
        if (ng_cpager_active)
        {
            if (cp.popins && ng_cpager_frame_popins())
                fprintf(cp.popins, "%d %u %u\n", f, ng_cpager_frame_popins(),
                        ng_stats()->vram_writes_mid - cp.mid_before);
            if (f >= CP_STARTUP && ng_cpager_frame_popins())
                cp.popin_frames++;
            cp_background();
            {
                /* NG_CP_WINDOW=N: the pager's figures every N frames (as the
                 * board's measuring build prints them, N = 300) */
                static int win = -1;
                static uint32_t h0, ph0, pb0, ask0, ahead0;
                static double ms0;
                if (win < 0)
                {
                    const char *e = getenv("NG_CP_WINDOW");
                    win = e ? atoi(e) : 0;
                }
                if (win > 0 && (f + 1) % win == 0)
                {
                    const ng_cpager_stats_t *c = ng_cpager_stats();
                    printf("cpwin %6d: %3u holds, %7.1f ms held, %3u pages in holds, %3u read ahead; asked %u (picture) %u (margin)\n",
                           f + 1, cp.holds - h0, cp.hold_ms - ms0, cp.pages_held - ph0, cp.pages_bg - pb0,
                           c->asked_must - ask0, c->asked_ahead - ahead0);
                    h0 = cp.holds;
                    ms0 = cp.hold_ms;
                    ph0 = cp.pages_held;
                    pb0 = cp.pages_bg;
                    ask0 = c->asked_must;
                    ahead0 = c->asked_ahead;
                }
            }
        }
#ifdef NG_DRAWSTATS
        {
            extern uint64_t ng_ds[8];
            static uint64_t last[8];
            if (f % 60 == 59)
            {
                printf("ds %5d", f);
                for (int i = 0; i < 8; i++)
                {
                    printf(" %7.0f", (double)(ng_ds[i] - last[i]) / 60.0);
                    last[i] = ng_ds[i];
                }
                printf("\n");
            }
        }
#endif
        const double t1 = now_s();
        t_core += t1 - t0;
        ng_ym_log_t log = ng_ym_take_log();
        if (f >= ymlog_from && f <= ymlog_to)
            for (int k = 0; k < log.n; k++)
                printf("ym %d.%03u %03x %02x\n", f, NG_YM_SAMPLE(log.entry[k]), NG_YM_REG(log.entry[k]),
                       NG_YM_DATA(log.entry[k]));
        if (sound)
        {
            const ng_ym_log_t *play = &log;
            if (vs_cache_kb)
            {
                /* this frame's log looked at; the last one played */
                ng_vcache_scan(&log);
                const int cnt = log.n < 4096 ? log.n : 4096;
                memcpy(vs_entries[vs_cur], log.entry, sizeof(uint32_t) * (size_t)cnt);
                const ng_ym_log_t now = {vs_entries[vs_cur], cnt, log.samples};
                vs_cur ^= 1;
                static ng_ym_log_t held;
                held = vs_prev;
                play = held.entry ? &held : NULL;
                vs_prev = now;
            }
            if (play)
            {
                const int n = use_ymfm ? ng_ymfm_frame(play, audio)
                              : board_audio ? (ng_synth_frame_n(play, audio, 735), 735)
                                            : ng_synth_frame(play, audio);
                if (cd_mode)
                    ng_cd_audio_mix(audio, n);
                t_synth += now_s() - t1;
                synth_samples += (uint64_t)n;
#ifdef HOST_SDL
                live_n = n;
#endif
                if (wav)
                {
                    fwrite(audio, 4, (size_t)n, wav);
                    wav_samples += (uint32_t)n;
                }
            }
            if (vs_cache_kb)
            {
                /* what the card gives in a frame */
                const uint32_t va_bl = ng_vcache_va_blocks();
                for (uint32_t k = 0; k < vs_kb_frame / 4; k++)
                {
                    uint32_t g;
                    uint8_t *dst;
                    if (!ng_vcache_take(&g, &dst))
                        break;
                    int region;
                    uint32_t b;
                    ng_vcache_where(g, va_bl, &region, &b);
                    memcpy(dst, (region ? rom.vb : rom.va) + (size_t)b * NG_VBLK, NG_VBLK);
                    ng_vcache_filled(g);
                }
            }
        }
#ifdef HOST_SDL
        if (live)
        {
            static uint8_t lvl[32];
            if (!lvl[31])
                for (int v = 0; v < 32; v++)
                    lvl[v] = (uint8_t)(v * 255 / 31);
            for (int i = 0; i < NG_W * NG_H; i++)
            {
                const uint16_t p = fb[i];
                live_px[i] = (uint32_t)lvl[(p >> 10) & 31] << 16 | (uint32_t)lvl[(p >> 5) & 31] << 8 | lvl[p & 31];
            }
            hsdl_present(live_px);
            hsdl_audio(audio, live_n);
            hsdl_pace();
        }
#endif
        if (dump_every && f % dump_every == 0)
            dump_ppm(outdir, f);
        if (video)
        {
            static uint8_t rgb[NG_W * NG_H * 3];
            for (int i = 0; i < NG_W * NG_H; i++)
            {
                const uint16_t p = fb[i];
                rgb[3 * i] = (uint8_t)(((p >> 10) & 31) * 255 / 31);
                rgb[3 * i + 1] = (uint8_t)(((p >> 5) & 31) * 255 / 31);
                rgb[3 * i + 2] = (uint8_t)((p & 31) * 255 / 31);
            }
            fwrite(rgb, 1, sizeof(rgb), video);
        }
        if (hash)
            fprintf(hash, "%d %08x\n", f, frame_hash());
        if (state_hash)
            fprintf(state_hash, "%d %08x\n", f, ng_state_crc());
        if (ramlog_path && ramlog_every > 0 && f % ramlog_every == 0)
        {
            static FILE *rl;
            if (!rl)
                rl = fopen(ramlog_path, "wb");
            for (int k = 0; rl && k < 0x8000; k++)
            {
                fputc(ng.ram[k] >> 8, rl);
                fputc(ng.ram[k] & 0xff, rl);
            }
        }
        if (f == dumpram_at)
        {
            snprintf(path, sizeof(path), "%s/ram_%d.bin", outdir, f);
            mkdir(outdir, 0755);
            FILE *r = fopen(path, "wb");
            if (r)
            {
                for (int k = 0; k < 0x8000; k++)
                {
                    fputc(ng.ram[k] >> 8, r);
                    fputc(ng.ram[k] & 0xff, r);
                }
                fclose(r);
            }
            /* and the video RAM in address order, little-endian words */
            snprintf(path, sizeof(path), "%s/vram_%d.bin", outdir, f);
            if ((r = fopen(path, "wb")))
            {
                for (unsigned a = 0, n; a < 0x8800; a += n)
                {
                    const uint16_t *w = ng_vram_run(a, &n);
                    fwrite(w, 2, n, r);
                }
                fclose(r);
            }
        }
        if (trace)
        {
            const uint32_t fn = (uint32_t)f;
            fwrite(&fn, 4, 1, trace);
            for (int s = NG_TRACE_SETS - 1; s > NG_TRACE_DRAWN; s--)
            {
                int m;
                const uint32_t *t = ng_frame_tiles(s, &m);
                trace_delta(trace, s, t, m);
            }
            int n;
            const uint32_t *tiles = ng_frame_tiles(NG_TRACE_DRAWN, &n);
            trace_delta(trace, NG_TRACE_DRAWN, tiles, n);
            tiles_sum += (uint32_t)n;
            if ((uint32_t)n > tiles_max)
                tiles_max = (uint32_t)n;
            /* distinct pages of the graphics (128 bytes a tile): 4 KB and 32 KB */
            static uint32_t seen4[1 << 15], seen32[1 << 12], stamp;
            stamp++;
            uint32_t p4 = 0, p32 = 0;
            for (int k = 0; k < n; k++)
            {
                const uint32_t t = tiles[k];
                if (seen4[(t >> 5) & ((1 << 15) - 1)] != stamp)
                {
                    seen4[(t >> 5) & ((1 << 15) - 1)] = stamp;
                    p4++;
                }
                if (seen32[(t >> 8) & ((1 << 12) - 1)] != stamp)
                {
                    seen32[(t >> 8) & ((1 << 12) - 1)] = stamp;
                    p32++;
                }
            }
            pages4_sum += p4;
            pages32_sum += p32;
            if (p4 > pages4_max)
                pages4_max = p4;
            if (p32 > pages32_max)
                pages32_max = p32;
        }
        {
            /* the most mid-frame VRAM and palette writes in a frame */
            const ng_stats_t *s = ng_stats();
            const uint32_t dv = s->vram_writes_mid - mid_last_v, dp = s->pal_writes_mid - mid_last_p;
            mid_last_v = s->vram_writes_mid;
            mid_last_p = s->pal_writes_mid;
            if (dv + dp > mid_max)
                mid_max = dv + dp;
            if (f >= 600 && dv + dp > mid_max_play)
                mid_max_play = dv + dp;
            if (f >= 600)
                mid_hist[dv + dp < 4096 ? (dv + dp) >> 6 : 64]++;
        }
        if (pcs_from >= 0 && f >= pcs_from && f < pcs_from + 60)
            printf("frame %d: 68000 %06x Z80 %04x\n", f, ng_m68k_pc(), ng_z80_pc());
        if (stats && (f + 1) % 60 == 0)
        {
            const ng_stats_t *s = ng_stats();
            printf("%5d: spins 68k %u z80 %u, irq2 %u, snd cmds %u reads %u, ym writes %u (max/frame %u), "
                   "mid-frame vram %u pal %u, sprites/line max %u, list restarts %u, vram reads %u addr writes %u, "
                   "vlog max %u full %u\n",
                   f + 1, s->m68k_spins - last.m68k_spins, s->z80_spins - last.z80_spins, s->irq2 - last.irq2,
                   s->sound_cmds - last.sound_cmds, s->sound_reads - last.sound_reads, s->ym_writes - last.ym_writes,
                   s->ym_log_max, s->vram_writes_mid - last.vram_writes_mid, s->pal_writes_mid - last.pal_writes_mid,
                   s->sprites_line_max, s->list_restarts - last.list_restarts, s->vram_reads - last.vram_reads,
                   s->vram_addr_writes - last.vram_addr_writes, s->vlog_max, s->vlog_full - last.vlog_full);
            last = *s;
        }
    }
#ifdef HOST_SDL
    if (live)
        hsdl_quit();
#endif
    frames = frames_run; /* for the summary: --live may stop early */
    if (sound && vs_cache_kb && vs_prev.entry)
    {
        /* the last frame's sound */
        const int n = board_audio ? (ng_synth_frame_n(&vs_prev, audio, 735), 735) : ng_synth_frame(&vs_prev, audio);
        if (wav)
        {
            fwrite(audio, 4, (size_t)n, wav);
            wav_samples += (uint32_t)n;
        }
    }
    if (ng_cpager_active)
    {
        const ng_cpager_stats_t *c = ng_cpager_stats();
        const int play = frames > CP_STARTUP ? frames - CP_STARTUP : 0;
        const double wall = play * CP_FRAME_MS + cp.hold_ms, minutes = play * CP_FRAME_MS / 60000.0;
        const double pm = minutes > 0 ? 1.0 / minutes : 0;
        printf("cpager (from frame %d, %.1f minutes): held %.2f%% of the time, %u holds (%.2f a minute with fewer than "
               "8 pages, %.2f with more), longest %.0f ms\n",
               CP_STARTUP, minutes, wall > 0 ? 100.0 * cp.hold_ms / wall : 0, cp.holds,
               (cp.holds - cp.holds_big) * pm, cp.holds_big * pm, cp.hold_max_ms);
        printf("cpager: stalls (holds over %.1f ms) %u, %.2f a minute with fewer than 8 pages, %u frames shown twice "
               "(%.3f%%)\n",
               cp.slack_ms, cp.stalls, cp.stalls_small * pm, cp.frames_lost, play ? 100.0 * cp.frames_lost / play : 0);
        printf("cpager: pop-in in %.2f frames a minute (%u rows in all); start (first %d frames) held %.0f ms; card %.1f "
               "MB a minute\n",
               cp.popin_frames * pm, c->popin_rows, CP_STARTUP, cp.startup_hold_ms,
               minutes > 0 ? (double)cp.bytes / 1048576.0 / (frames * CP_FRAME_MS / 60000.0) : 0);
        printf("cpager: pages asked for %u (picture) %u (margin) %u (pop-in), read %u (%u held, %u in the background), "
               "%u distinct (%u KB); evicted %u, dropped %u, no slot %u, queue max %u\n",
               c->asked_must, c->asked_ahead, c->asked_popin, c->read, cp.pages_held, cp.pages_bg, c->used_pages,
               c->used_pages * (cp.page >> 10), c->evicted, c->dropped, c->no_slot, c->queue_max);
        printf("cpager: dry runs line by line (sprite 0 chained): %u\n", ng_video_dry_exact_runs());
        ng_video_dry_check_report();
        if (cp.popins)
            fclose(cp.popins);
    }
    if (vs_cache_kb)
    {
        const ng_vcache_stats_t *v = ng_vcache_stats();
        printf("vstream: %u blocks asked, %u read, %u dropped, queue max %u; missed %u blocks (%u bytes)\n", v->asked,
               v->read, v->dropped, v->queue_max, v->miss_runs, v->misses);
    }
    if (wav)
    {
        fseek(wav, 0, SEEK_SET);
        wav_header(wav, wav_samples, rate);
        fclose(wav);
    }
    if (hash)
        fclose(hash);
    if (state_hash)
        fclose(state_hash);
    if (video)
        fclose(video);
    if (trace)
        fclose(trace);
    if (profile_path)
        write_profile(profile_path);
#ifdef NG_Z80_PROFILE
    {
        extern uint32_t ng_z80_prof[0x10000];
        uint64_t total = 0;
        for (int i = 0; i < 0x10000; i++)
            total += ng_z80_prof[i];
        printf("z80 instructions: %llu (%.0f a frame); the most run:\n", (unsigned long long)total, (double)total / frames);
        {
            FILE *zf = fopen("z80prof.bin", "wb");
            if (zf)
            {
                fwrite(ng_z80_prof, sizeof(uint32_t), 0x10000, zf);
                fclose(zf);
            }
            extern uint32_t ng_z80_ops[0x10000];
            zf = fopen("z80ops.bin", "wb");
            if (zf)
            {
                fwrite(ng_z80_ops, sizeof(uint32_t), 0x10000, zf);
                fclose(zf);
            }
        }
        for (int k = 0; k < 40; k++)
        {
            int best = 0;
            for (int i = 1; i < 0x10000; i++)
                if (ng_z80_prof[i] > ng_z80_prof[best])
                    best = i;
            if (!ng_z80_prof[best])
                break;
            printf("  %04x %10u %5.1f%%\n", best, ng_z80_prof[best], 100.0 * ng_z80_prof[best] / (double)total);
            ng_z80_prof[best] = 0;
        }
    }
#endif
    {
        const ng_stats_t *s = ng_stats();
        uint64_t lines = 0, acc = 0;
        for (int i = 0; i <= 96; i++)
            lines += s->line_hist[i];
        int p50 = -1, p99 = -1;
        for (int i = 0; i <= 96; i++)
        {
            acc += s->line_hist[i];
            if (p50 < 0 && acc * 100 >= lines * 50)
                p50 = i;
            if (p99 < 0 && acc * 100 >= lines * 99)
                p99 = i;
        }
        printf("sprites per line: p50 %d, p99 %d, max %u (%.2f%% of lines at 96); irq2 %u, mid-frame VRAM writes %u, "
               "REG_SOUND reads %u, YM writes/frame max %u, mid-frame VRAM+palette writes/frame max %u\n",
               p50, p99, s->sprites_line_max, lines ? 100.0 * s->line_hist[96] / (double)lines : 0.0, s->irq2,
               s->vram_writes_mid, s->sound_reads, s->ym_log_max, mid_max);
        {
            uint32_t tot = 0, acc = 0;
            int p99 = 0;
            for (int i = 0; i <= 64; i++)
                tot += mid_hist[i];
            for (int i = 0; i <= 64; i++)
            {
                acc += mid_hist[i];
                if (acc * 100ull >= tot * 99ull)
                {
                    p99 = (i + 1) * 64;
                    break;
                }
            }
            printf("mid-frame writes/frame from frame 600: max %u, p99 < %d\n", mid_max_play, p99);
            printf("palette bank changes %u, shadow changes %u, cold video RAM accesses %u\n", s->palbank_changes,
                   s->shadow_changes, s->vram_cold);
        }
        if (trace)
        {
            printf("distinct tiles drawn: %u (%u KB)\n", trace_distinct, trace_distinct / 8);
            printf("sprite tiles per frame: mean %.0f, max %u (%.0f KB, %u KB)\n", (double)tiles_sum / frames,
                   tiles_max, tiles_sum / (double)frames * 128 / 1024, tiles_max * 128 / 1024);
            printf("graphics pages per frame: 4 KB mean %.0f max %u (%.0f KB, %u KB); 32 KB mean %.1f max %u "
                   "(%.0f KB, %u KB)\n",
                   (double)pages4_sum / frames, pages4_max, pages4_sum * 4.0 / frames, pages4_max * 4,
                   (double)pages32_sum / frames, pages32_max, pages32_sum * 32.0 / frames, pages32_max * 32);
        }
    }
    if (rom.mvs)
    {
        int y, mo, d, wd, h, mi, s;
        ng_rtc_get_time(&y, &mo, &d, &wd, &h, &mi, &s);
        printf("MVS: the calendar at %04d-%02d-%02d %02d:%02d:%02d (day %d); %u watchdog resets\n", y, mo, d, h, mi, s,
               wd, ng_stats()->watchdog_resets);
        printf("backup RAM: written in %d frames", backup_frames);
        if (backup_frames)
            printf(" (%d-%d)", backup_first, backup_last);
        printf(", past the BIOS's 256 bytes in %d", backup_game_frames);
        if (backup_game_frames)
            printf(" (%d-%d)", backup_game_first, backup_game_last);
        printf("; saved each second: %u times, %u sectors (%.1f a time), %u changed sectors not marked", backup_saves,
               backup_sectors_saved, backup_saves ? (double)backup_sectors_saved / backup_saves : 0.0, backup_missed);
        if (backup_path && (backup_frames || backup_new))
        {
            FILE *bf = fopen(backup_path, "wb");
            if (!bf || fwrite(backup, 1, sizeof(backup), bf) != sizeof(backup))
                printf(", cannot save to %s", backup_path);
            else
                printf(", saved to %s", backup_path);
            if (bf)
                fclose(bf);
        }
        printf("\n");
    }
    if (cd_mode)
        load_report(frames_run);
    if (cd_mode)
    {
        printf("backup RAM: written in %d frames", bram_frames);
        if (bram_path && (bram_frames || bram_new))
        {
            FILE *bf = fopen(bram_path, "wb");
            if (bf && fwrite(bram, 1, sizeof(bram), bf) == sizeof(bram))
                printf(", saved to %s", bram_path);
            if (bf)
                fclose(bf);
        }
        printf("\n");
    }
    if (memcard_path)
    {
        printf("memory card: written in %d frames", memcard_frames);
        if (memcard_frames)
            printf(" (%d-%d)", memcard_first, memcard_last);
        if (memcard_frames || memcard_new)
        {
            FILE *mf = fopen(memcard_path, "wb");
            if (!mf || fwrite(memcard, 1, sizeof(memcard), mf) != sizeof(memcard))
                printf(", cannot save to %s", memcard_path);
            else
                printf(", saved to %s", memcard_path);
            if (mf)
                fclose(mf);
        }
        printf("\n");
    }
    if (paced)
        printf("paced: %d rows out of order\n", paced_bad);
    if (async_draw)
        printf("async: %d waits for rows (frame ends included), %.1f a frame\n", async_waits,
               (double)async_waits / frames);
    if (async_draw)
    {
        printf("async waits by line:");
        for (int i = 0; i < 17; i++)
            printf(" %d-%d:%.1f", i * 16, i * 16 + 15, (double)async_hist[i] / frames);
        printf("\n");
    }
    printf("%d frames: core %.3f ms/frame", frames, 1000.0 * t_core / (frames ? frames : 1));
    if (sound && synth_samples)
        printf(", synthesis %.3f ms/frame (%.3f us/sample)", 1000.0 * t_synth / frames, 1e6 * t_synth / (double)synth_samples);
    printf("\n");
    return 0;
}
