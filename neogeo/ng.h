/*
 * The Neo-Geo core: an AES (home console) with the cartridge's data in
 * memory, run a frame at a time.
 *
 *   - ng_start(): the BIOS and the cartridge's regions (the Darksoft
 *     folder's files, see ng_rom_t), then ng_run_frame() once per frame.
 *   - The picture: NG_W x NG_H, RGB555 (r << 10 | g << 5 | b), drawn into
 *     the framebuffer given with ng_set_framebuffer(), a line at a time as the
 *     frame runs.
 *   - The sound: the 68000's frame runs the Z80 and the YM2610's timers and
 *     flags with it (they talk both ways through the sound latches). The
 *     YM2610's register writes are logged with the sample they come before
 *     (ng_ym_take_log()); ng_synth (another core, a frame behind) turns them
 *     into sound.
 *
 * The timing is MAME's (neogeo.cpp, neogeo_spr.cpp, neogeo_v.cpp): the
 * 68000 at 12 MHz, 264 lines of 768 of its cycles, the Z80 at a third of it,
 * the YM2610's FM samples every 72 Z80 cycles. A frame starts at the start of
 * line 240 (vblank), so that the input given to a frame is read by its
 * vblank interrupt and the picture it shows is complete when it returns.
 */
#ifndef NG_H_INCLUDED
#define NG_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NG_W 320
#define NG_H 224
#define NG_LINES 264
#define NG_LINE_CYCLES 768u
#define NG_FRAME_CYCLES (NG_LINES * NG_LINE_CYCLES) /* 202,752 */
#define NG_Z80_PER_FRAME (NG_FRAME_CYCLES / 3u)     /* 67,584 */
#define NG_FM_DIV 72u                               /* Z80 cycles a YM2610 FM sample */
#define NG_FM_RATE 55556                            /* 4 MHz / 72, rounded */
#define NG_PIC_TOP 16                               /* the first line shown */

/* The inputs (ng_run_frame), set = pressed. Player 1 in bits 0-7, player 2
 * the same in bits 8-15. */
#define NG_IN_UP 0x01u
#define NG_IN_DOWN 0x02u
#define NG_IN_LEFT 0x04u
#define NG_IN_RIGHT 0x08u
#define NG_IN_A 0x10u
#define NG_IN_B 0x20u
#define NG_IN_C 0x40u
#define NG_IN_D 0x80u
#define NG_IN_P2(b) ((uint32_t)(b) << 8)
#define NG_IN_START1 0x10000u
#define NG_IN_SELECT1 0x20000u
#define NG_IN_START2 0x40000u
#define NG_IN_SELECT2 0x80000u
/* the MVS's (ng_rom_t.mvs) */
#define NG_IN_COIN1 0x100000u
#define NG_IN_COIN2 0x200000u
#define NG_IN_SERVICE 0x400000u /* the service coin */
#define NG_IN_TEST 0x800000u    /* the test button: the BIOS's menu */

/* The data. The 68000's (bios, p) are 16-bit words in the host's byte order
 * (little-endian: Darksoft's prom and the BIOS files are). c is the sprites' graphics as MAME's sprite region (Darksoft's
 * crom0); vb is NULL when the samples of ADPCM-B are those of ADPCM-A.
 * The graphics may be in two parts: bytes 0 .. c_split - 1 at c, the rest at
 * c_hi (c_hi NULL: all at c). Samples past va_size / vb_size play as silence
 * (a board that cannot hold them all). */
typedef struct
{
    const uint16_t *bios; /* 128 KB */
    const uint16_t *p;
    uint32_t p_size;
    const uint8_t *s, *m1, *c, *va, *vb;
    uint32_t s_size, m1_size, c_size, va_size, vb_size;
    const uint8_t *c_hi;
    uint32_t c_split;
    /* The MVS (the arcade board, MAME's: an MV-1 with one slot and a memory
     * card) instead of the AES: bios is an MVS BIOS (Europe's sp-s2.sp1, or
     * the UniBIOS), with the coins, the DIP switches, the backup RAM
     * (ng_set_backup_ram), the calendar clock and the watchdog. sfix: the
     * BIOS's fix tiles (sfix.sfix, 128 KB, packed as s), sm1: the Z80's BIOS
     * (sm1.sm1, its first 32 KB), shown and run until the BIOS switches to
     * the cartridge's; NULL: the cartridge's always (as a board without the
     * ROM). */
    int mvs;
    const uint8_t *sfix, *sm1;
    /* The cartridge's protection chip that works while the game runs
     * (NG_PROT_*, from ng_protection()); the data is decrypted already, as
     * Darksoft's is. cart_ram: the PVC's RAM, NG_CART_RAM_WORDS the front end
     * keeps (for NG_PROT_PVC only; cleared at power on). */
    int prot;
    uint16_t *cart_ram;
    /* The fix layer's banks: the NEO-CMC cartridges with more than 128 KB of
     * fix tiles pick a 128 KB bank per row (or per row and 6 columns) from
     * video RAM 0x7500-0x75ff (NG_FIX_BANK_*, from ng_fix_banking()). */
    int fix_bank;
    /* set by ng_start_cd() (the Neo Geo CD: p, c, s, m1 and va its RAM);
     * 0 from a front end */
    int cd;
} ng_rom_t;

enum
{
    NG_PROT_NONE,
    NG_PROT_CT0,         /* Fatal Fury 2, Super Sidekicks */
    NG_PROT_SMA_KOF99,   /* the SMA chip's bank offsets and registers: */
    NG_PROT_SMA_GAROU,
    NG_PROT_SMA_GAROUH,
    NG_PROT_SMA_MSLUG3,
    NG_PROT_SMA_MSLUG3A,
    NG_PROT_SMA_KOF2000,
    NG_PROT_PVC          /* Metal Slug 5, SNK vs. Capcom, King of Fighters 2003 */
};
#define NG_CART_RAM_WORDS 0x1000u
/* the protection of MAME's machine (ng_games.h's ng_machine_names[]) */
int ng_protection(const char *machine);

enum
{
    NG_FIX_BANK_NONE,
    NG_FIX_BANK_GAROU,  /* a bank per row, set by markers (MAME's FIX_BANKTYPE_GAROU) */
    NG_FIX_BANK_KOF2000 /* a bank per row and 6 columns (FIX_BANKTYPE_KOF2000) */
};
/* the fix layer's banking of MAME's machine */
int ng_fix_banking(const char *machine);

/* --- The Neo Geo CD ------------------------------------------------------------
 * The CDZ and the front and top loaders (ng_start_cd()): the AES's chips with
 * RAM where a cartridge has ROM, which the BIOS fills from the disc - the
 * program (2 MB), the sprites' graphics (4 MB), the samples (1 MB), the Z80's
 * program and RAM (64 KB) and the fix layer's tiles (128 KB) - and an 8 KB
 * backup RAM in place of the memory card (the saves). The front end provides
 * the memory (PSRAM on a board); ng_rom_t's p, c, s, m1 and va then point at
 * it. The graphics are kept in the drawing's form (ng_c_pack's and
 * ng_s_pack's), converted as they are written. The program's 64 KB at
 * 0x100000 are the work RAM (ng_t.ram) as on the AES: that part of prg is not
 * used. The drive, its controller (an LC8951) and the CD's DMA are Geolith's
 * (ng_cd.c). */
#define NG_CD_BIOS_BYTES 0x80000u
#define NG_CD_PRG_BYTES 0x200000u
#define NG_CD_SPR_BYTES 0x400000u
#define NG_CD_PCM_BYTES 0x100000u
#define NG_CD_Z80_BYTES 0x10000u
#define NG_CD_FIX_BYTES 0x20000u
#define NG_CD_BRAM_BYTES 0x2000u
#define NG_CD_SECTOR_BUF_BYTES 0x10000u /* the LC8951's buffer */
#define NG_CD_AUDIO_BYTES 8752u         /* the CD audio: a sector and two frames of samples */
#define NG_CD_DATA_BYTES 2048u          /* a data sector as the drive reads it */

enum
{
    NG_CD_BIOS_UNKNOWN,
    NG_CD_BIOS_FRONT, /* front-sp1.bin, the front loader: the drive at 1x */
    NG_CD_BIOS_TOP,   /* top-sp1.bin, the top loader: 1x */
    NG_CD_BIOS_CDZ,   /* neocd.bin, the CDZ: data at 2x */
    NG_CD_BIOS_UNI    /* uni-bioscd.rom, the UniBIOS CD: as the CDZ */
};
enum
{
    NG_CD_REGION_JP,
    NG_CD_REGION_US,
    NG_CD_REGION_EU
};

/* The disc, as the drive reads it: tracks 1..tracks(), each from LBA
 * track_start(t) (the 2-second pregap of the first not counted: MSF = LBA +
 * 150) to the next one's start or the lead-out; read_data() a data track's
 * sector's 2048 bytes, read_audio() an audio track's 588 stereo samples (0:
 * could not, the sector is silence). */
typedef struct
{
    unsigned (*tracks)(void);
    uint32_t (*track_start)(unsigned track);
    int (*track_is_audio)(unsigned track);
    uint32_t (*leadout)(void);
    int (*read_data)(uint32_t lba, uint8_t *out);
    int (*read_audio)(uint32_t lba, int16_t *out);
} ng_cd_disc_t;

typedef struct
{
    const uint16_t *bios; /* NG_CD_BIOS_BYTES, in little-endian words as MAME's files */
    uint16_t *prg;        /* NG_CD_PRG_BYTES, the 68000's words */
    uint8_t *spr;         /* NG_CD_SPR_BYTES */
    uint8_t *pcm;         /* NG_CD_PCM_BYTES */
    uint8_t *z80;         /* NG_CD_Z80_BYTES */
    uint8_t *fix;         /* NG_CD_FIX_BYTES */
    uint8_t *bram;        /* NG_CD_BRAM_BYTES, which the front end keeps (loaded, saved) */
    uint8_t *sectors;     /* NG_CD_SECTOR_BUF_BYTES */
    int16_t *audio;       /* NG_CD_AUDIO_BYTES */
    uint8_t *data;        /* NG_CD_DATA_BYTES (not on the stack: core 0's is 4 KB on the board) */
    int region;           /* NG_CD_REGION_* */
    const ng_cd_disc_t *disc; /* NULL: no disc in the drive */
} ng_cd_t;

/* the BIOS's kind (NG_CD_BIOS_*), from its vectors */
int ng_cd_bios_kind(const uint16_t *bios);
/* A new backup RAM (no save yet): cleared, and for the UniBIOS the settings
 * Geolith gives it - the CDZ's mode, the region - so that it starts as a
 * CDZ. */
void ng_cd_bram_new(uint8_t *bram, int bios_kind, int region);
/* after ng_init(), with the video RAM's and the palette's memory set; the
 * RAM is cleared but for bram. 0: no BIOS of a kind it knows, or memory
 * missing. ng_memcard_written() tells of changes to bram. */
int ng_start_cd(const ng_cd_t *cd);
/* The CDZ's and the UniBIOS's data sectors `times` as fast as their 2x
 * drive (1: its speed); the CD audio keeps its speed, the front and top
 * loaders theirs (1x: their BIOS falls behind at 2x). 2 loads in half the
 * time with the same sectors (16 discs checked); at 3 the BIOS reads
 * sectors again, the CDZ's loses some games' loads. A setting: kept across
 * resets and ng_start_cd(). */
void ng_cd_set_load_speed(unsigned times);
/* The samples' memory as the machine sees it: a fill is set a piece a frame
 * (ng_cd.c, pcm_due), so whoever reads ng_cd_t.pcm other than the sound
 * (a comparison, a saved state) calls this first. */
void ng_cd_pcm_settle(void);
/* The CD audio of the last frame (after ng_run_frame()): stereo samples at
 * 44.1 kHz, as many as the frame's time holds (745 or 746), as the drive
 * played them. 0: silence (nothing played). */
int ng_cd_audio(const int16_t **samples);
/* adds the last frame's CD audio to n stereo samples of out (clipped),
 * stretched to n (735 a frame at 60 Hz) */
void ng_cd_audio_mix(int16_t *out, int n);
/* the same with a frame's CD audio the front end kept (m samples of
 * ng_cd_audio()'s, at most NG_CD_AUDIO_FRAME_MAX): where another core makes
 * the sound later; one caller only (it keeps a few samples for the next) */
#define NG_CD_AUDIO_FRAME_MAX 800
void ng_cd_mix(const int16_t *in, int m, int16_t *out, int n);

/* the machine's state, cleared; the tables the drawing uses */
void ng_init(void);
/* 0: the data does not make a cartridge (sizes) */
int ng_start(const ng_rom_t *rom);
/* the reset button */
void ng_reset(void);
/* Off and on again while the game runs: the work RAM, the video RAM and the
 * palette cleared as at power on, then a reset (the time goes on, as with
 * ng_reset()). The UniBIOS reads its settings - region and mode - at power
 * on only. */
void ng_power_cycle(void);

void ng_set_framebuffer(uint16_t *fb, int stride);
void ng_run_frame(uint32_t inputs);

/* The AES memory card: a 2 KB card (SNK's NEO-IC8), NG_MEMCARD_BYTES the
 * front end keeps - loaded from and saved to a file - and gives here, after
 * ng_init(); NULL (the default): no card in the slot. ng_memcard_written()
 * says whether the 68000 has changed the card since it was last asked (and
 * clears that): the time to save it. */
#define NG_MEMCARD_BYTES 0x800u
void ng_set_memcard(uint8_t *card);
int ng_memcard_written(void);
/* A new card: as the BIOS (UniBIOS 4.0) leaves a blank card it has
 * formatted, so a game can save to it at once (SNK sold its cards
 * formatted). A blank card - all zeros - has to be formatted in the BIOS's
 * memory card manager first. */
void ng_memcard_format(uint8_t *card);

/* The MVS's backup RAM: 64 KB at 0xd00000, NG_BACKUP_WORDS words in the
 * host's byte order (MAME's saveram file is the same bytes), which the
 * front end keeps - loaded and saved - and gives here after ng_init(), before
 * ng_start(); all zeros the first time (the BIOS sets it up).
 * ng_backup_written(): what has changed since it was last asked (and
 * clears it): NG_BACKUP_ANY, and NG_BACKUP_GAME for a change past the
 * first 256 bytes - the BIOS's own, where it counts the frames and the play
 * time every frame - such as a high score or the soft DIP switches.
 * ng_backup_sectors(): the 512-byte sectors changed since it was last asked
 * (bit n of sectors[n / 32] sector n), added to sectors[], and cleared - the
 * ones to write to the card. */
#define NG_BACKUP_WORDS 0x8000u
#define NG_BACKUP_SECTORS 128u
#define NG_BACKUP_ANY 1
#define NG_BACKUP_GAME 2
void ng_set_backup_ram(uint16_t *words);
int ng_backup_written(void);
void ng_backup_sectors(uint32_t sectors[NG_BACKUP_SECTORS / 32]);
/* The MVS's DIP switches on, bit n switch n + 1 (1 the BIOS's setting mode,
 * 2 VS cabinet, 3 mahjong panel, 4-5 cabinet number, 6 link, 7 free play,
 * 8 freeze); 0 (all off) the default. */
void ng_set_dips(unsigned on);
/* The MVS's calendar clock: the time it starts from (it then runs with the
 * machine), and the time now. year 2000-2099, month 1-12, wday 0-6 (0
 * Sunday). */
void ng_rtc_set_time(int year, int month, int day, int wday, int hour, int min, int sec);
void ng_rtc_get_time(int *year, int *month, int *day, int *wday, int *hour, int *min, int *sec);

/* Drawing in step with a display (the board). With a hook, ng_run_frame()
 * draws each row of the picture as the 68000 passes its line (it runs in
 * slices of a line while rows are due), and calls hook(row) just before
 * row `row` (0 .. NG_H - 1) is drawn: the board waits there until the
 * display has sent that row of the last picture. NULL (the default): the
 * rows are drawn when something is about to change them, or at the frame's
 * end. Either way each row is what MAME's line timing makes of it: the
 * pictures are the same. */
void ng_set_row_hook(void (*hook)(int row));
/* hook(row) just after row `row` of the picture was drawn, by the core that
 * drew it (an overlay of the board's, drawn over that row). NULL: none. */
void ng_set_row_drawn_hook(void (*hook)(int row));
/* 0: the next frames' pictures are not drawn (the frameskip); the machine
 * runs the same. Also from the graphics pager's hold (ng_cpager_set_hold()),
 * before the frame's first row is handed over: the rest of that frame is
 * not drawn. */
void ng_set_draw(int on);
/* Drawing on other cores (the board's core0 and core1): the line starts due
 * are only handed over; the drawers call ng_video_work(row_ok), which does
 * the next piece of work there is (1) or none (0): a line's sprite list (in
 * order, one drawer at a time) or a row (row_ok(row) says whether row `row`
 * may be drawn yet; different rows may be drawn at the same time). Before
 * anything that changes the picture (the video RAM, the palette, the video
 * registers) and at the frame's end the core calls wait(), which returns
 * once ng_video_pending() is 0: so each row is drawn from the state at its
 * line start, as inline. The row hook is called by the drawers. NULL: drawn
 * inline (the default); set between frames. */
void ng_set_draw_async(void (*wait)(void));
/* the host's tests: tick() is called after line starts are handed over
 * (async), to draw some of them then, as the board's other core would */
void ng_set_draw_tick(void (*tick)(void));
int ng_video_pending(void);
int ng_video_work(int (*row_ok)(int row));
/* The sprites' rows a row draws, fetched ahead into SRAM (on the board by
 * the XIP's stream and the DMA, past the cache) before the row is drawn;
 * with it the sprites' video RAM writes logged instead of waited for (with
 * drawing on other cores). mem: `bytes` of SRAM, ng_sprite_fetch_min_bytes()
 * .. ng_sprite_fetch_bytes() (the rest of the log's room); NULL: the rows
 * read where they are, the default. Set at a game's start, once its
 * graphics are in (with ng_start()'s rom: the stream reads PSRAM as it is).
 * 0: not set (no DMA channels free, too little memory). */
uint32_t ng_sprite_fetch_bytes(void);
uint32_t ng_sprite_fetch_min_bytes(void);
int ng_set_sprite_fetch(void *mem, uint32_t bytes);

typedef struct
{
    uint32_t frames;
    uint32_t m68k_spins, z80_spins;
    uint32_t vram_writes_mid; /* VRAM writes during the frame's lines 16-239 */
    uint32_t pal_writes_mid;
    uint32_t irq2;            /* raster interrupts taken */
    uint32_t sound_reads;     /* reads of REG_SOUND */
    uint32_t sound_cmds;
    uint32_t ym_writes;
    uint32_t ym_log_max;      /* most register writes in a frame */
    uint32_t sprites_line_max; /* most sprites listed on a line */
    uint32_t line_hist[97];    /* the lines listed with n sprites */
    uint32_t palbank_changes, shadow_changes;
    uint32_t vram_cold; /* port accesses to the cold video RAM (ng_set_vram_cold) */
    uint32_t c_rows;    /* sprite rows drawn at full width, not transparent */
    uint32_t listed;    /* the line lists' entries */
    uint32_t fetch_waits; /* a row's drawing found its next sprite's row not fetched yet */
    uint32_t list_restarts; /* line lists made afresh (all sprites tested) */
    uint32_t vram_reads;    /* reads of REG_VRAMRW */
    uint32_t vlog_full;     /* sprite VRAM writes that waited, the log full */
    uint32_t vlog_max;      /* the most writes in the log */
    uint32_t vram_same;     /* VRAM writes of the value there already (left out) */
    uint32_t vram_addr_writes; /* writes of REG_VRAMADDR */
    uint32_t watchdog_resets;  /* the MVS's */
} ng_stats_t;
const ng_stats_t *ng_stats(void);
/* For a diagnosis: the colours the drawing uses now (the bank shown, 0x1000
 * RGB555 pens) and the output latch (NG_LATCH_* in ng_internal.h). */
const uint16_t *ng_debug_pens(void);
unsigned ng_debug_latch(void);

/* The sprites' graphics as the drawing reads them: Darksoft's crom0 with
 * each 128-byte tile converted in place to 16 rows of 8 bytes, a row's 16
 * pixels left to right in 4-bit nibbles from bit 0 (a row is one aligned
 * 8-byte read). ng_rom_t.c is in this form; size a multiple of 128. */
void ng_c_pack(uint8_t *c, uint32_t size);

/* The fix layer's tiles as the drawing reads them: srom with each 32-byte
 * tile converted in place to 8 rows of 4 bytes, a row's 8 pixels left to
 * right in nibbles from bit 0. ng_rom_t.s is in this form. */
void ng_s_pack(uint8_t *s, uint32_t size);

/* The video RAM the drawing never reads (sprites 381-447's maps and two
 * unused areas): NG_VRAM_COLD words, which the front end provides (PSRAM on
 * a board) before ng_start(). */
#define NG_VRAM_COLD ((0x7000u - 0x5f40u) + (0x8000u - 0x7600u) + (0x8800u - 0x8700u))
void ng_set_vram_cold(uint16_t *words);

/* The palette RAM as the 68000 wrote it, both banks: NG_PALETTE_WORDS words,
 * which the front end provides (PSRAM on a board) before ng_start(). The
 * drawing reads only its own copy of the bank shown, in colours (16-bit
 * words for both: 16 KB of SRAM saved). */
#define NG_PALETTE_WORDS 0x2000u
void ng_set_palette_ram(uint16_t *words);

/* The video RAM in address order, for a checksum: the run of words from
 * word address addr (< 0x8800) on that are stored together, and its
 * length. */
const uint16_t *ng_vram_run(unsigned addr, unsigned *n);

/* A CRC32 of the machine's state - the 68000's RAM, the video RAM but for
 * the line lists (which only drawn frames make), the palette and the Z80's
 * RAM - for comparing a board's run with the host's whether or not frames
 * were drawn. */
uint32_t ng_state_crc(void);

/* The Z80's hot pages: the 256-byte pages of its program it fetches most,
 * kept in `slots` x 256 bytes of fast memory (at most 64). After
 * ng_start(): ng_z80_hot_bytes(slots) is the memory it needs (0: none),
 * ng_set_z80_hot(mem, slots) uses it (NULL: none) and returns the slots in
 * use. The machine runs the same with or without them. */
uint32_t ng_z80_hot_bytes(int slots);
int ng_set_z80_hot(void *mem, int slots);

/* The machine's work RAM (64 KB, SRAM) as scratch memory, for a board's
 * copy of a game's data into flash: only while no game runs (before
 * ng_start(), which clears it). */
void *ng_scratch(uint32_t *size);

/* the board's stats build (NG_PROFILE, ng_internal.h): cycles per part */
extern uint32_t ng_prof[4];
#define NG_PROF_DRAW 0 /* the rows */
#define NG_PROF_LIST 1 /* the line lists */
#define NG_PROF_Z80 2
#define NG_PROF_FIX 3 /* the fix layer, within the rows */

/* the 68000's and the Z80's program counters (the host's --trace) */
uint32_t ng_m68k_pc(void);
uint32_t ng_z80_pc(void);

/* --- The YM2610's register log ----------------------------------------------
 * A frame's writes: (sample << 18) | (register << 8) | data, where register
 * is 0x000-0x1ff (0x100 and up: the second address port) or NG_YM_TIMER_A
 * (timer A expired with CSM on: the FM channels' CSM key on) or NG_YM_RESET,
 * and sample is
 * the frame's FM sample the write comes before (0 .. samples-1). */
#define NG_YM_LOG_MAX 512
#define NG_YM_TIMER_A 0x200u
#define NG_YM_RESET 0x201u /* the chip reset (the game's reset) */
#define NG_YM_ENTRY(sample, reg, data) (((uint32_t)(sample) << 18) | ((uint32_t)(reg) << 8) | (uint32_t)(data))
#define NG_YM_SAMPLE(e) ((e) >> 18)
#define NG_YM_REG(e) (((e) >> 8) & 0x3ffu)
#define NG_YM_DATA(e) ((e) & 0xffu)
typedef struct
{
    const uint32_t *entry;
    int n;
    int samples; /* the frame's FM samples */
} ng_ym_log_t;
/* the log of the frame just run; valid until the next ng_run_frame() */
ng_ym_log_t ng_ym_take_log(void);

/* The paging study (ng_host --trace; host builds with NG_TRACE only): per
 * frame three sets of sprite tiles (16x16 codes, 128 bytes each in the
 * graphics): NG_TRACE_DRAWN the tiles the frame drew; NG_TRACE_FORESEEN those
 * a look at the picture's first line could know, a dry run of the picture
 * over the video RAM as it is then (before any write made while it is
 * shown); NG_TRACE_MARGIN the same with NG_TRACE_MARGIN_PX more lines above
 * and below and pixels left and right. ng_frame_tiles() returns a set (NULL
 * unless enabled) and empties it. */
#define NG_TRACE_DRAWN 0
#define NG_TRACE_FORESEEN 1
#define NG_TRACE_MARGIN 2
#define NG_TRACE_SETS 3
#define NG_TRACE_MARGIN_PX 32
void ng_trace_tiles(int on);
/* the pager's dry runs done line by line (sprite 0 chained) */
uint32_t ng_video_dry_exact_runs(void);
/* host builds (NG_TRACE): NG_DRYCHECK=1's result */
void ng_video_dry_check_report(void);
const uint32_t *ng_frame_tiles(int set, int *n);

#ifdef __cplusplus
}
#endif

#endif
