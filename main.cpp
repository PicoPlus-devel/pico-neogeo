/*
 * picoNeoGeo - Neo-Geo AES games for RP2350 boards with HSTX video output
 * and PSRAM.
 *
 * Boots the pico_shared framework, finds the games on the SD card, and runs
 * the machine (neogeo/) one frame per display frame. The core has no Pico
 * dependencies and is shared with the host harness in hosttest/; this file
 * wires it to the display, audio and controller drivers and to the settings
 * menu.
 *
 * The games:
 *   - each in a folder of /roms/neogeo named after its MAME set (Darksoft's
 *     layout: prom, crom0, srom, m1rom, vroma0, and vromb0 for some), or a
 *     NeoSD .neo file there, with the UniBIOS (uni-bios.rom, or its zip as
 *     released) in /roms/neogeo; the first start makes the game's optimized
 *     copy (ngo.h) from them;
 *   - the list of games is pico_shared's carousel, with the pictures in
 *     /metadata/neogeo (tools/mkpictures.py);
 *   - the machine's data goes into PSRAM, the hottest first (the program,
 *     the Z80's, the fix layer, the sprites' graphics, the samples); what
 *     does not fit is copied into flash once (a restart follows) and read
 *     from there.
 *
 * The picture is 320x224, on pico_shared's 320x240 canvas between 8 black
 * rows above and below. It is drawn as the machine runs, a row at a time
 * (the Neo-Geo's raster effects and mid-frame writes need the rows drawn in
 * their order with the 68000), one frame behind the display: a row is drawn
 * once the display has sent that row of the last picture (rowHook), so the
 * display shows each picture whole, a frame later. The machine's frame thus
 * runs in step with the display's scan, with up to a frame of slack.
 *
 * The board runs at 384 MHz: the 68000, the Z80 and the drawing on core0;
 * the YM2610's sound on core1 between the display's interrupts, a frame
 * behind, from the register writes the Z80 made (ng_synth).
 *
 * Built from pico-cps1's main.cpp.
 */

#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cctype>

#include "pico/stdlib.h"
#include <stdarg.h>
#include "hardware/uart.h"
#include "hardware/flash.h"
#include "hardware/vreg.h"
#include "hardware/watchdog.h"

#include "ff.h"
#include "tusb.h"

#include "FrensHelpers.h"
#include "FrensFonts.h"
#include "gamepad.h"
#include "menu.h"
#include "menu_settings.h"
#include "nespad.h"
#include "settings.h"
#include "vumeter.h"
#include "wiipad.h"

#include "PicoPlusPsram.h"
#include "hardware/xip_cache.h"
#include "miniz.h"

#include <malloc.h>
#include <unistd.h>

#include "carousel.h"
#include "ng.h"
#include "ng_cpager.h"

#if BOOTLOADER_BUILD
// pico-bootLoader leaves the emulator out of its menu on a board without PSRAM.
#include "pico/binary_info.h"
bi_decl(bi_program_feature("requires:psram"));
#endif
#include "ng_games.h"
#include "ng_synth.h"
#include "ng_vcache.h"
#include "ng_placeholder.h"
#include "ngcd_disc.h"
#include "diskio.h" // disk_read(): the disc's files by their map (cdMap)
#include "ngmame.h"
#include "ngo.h"
#include "sdstream.h"

#if !FRENS_VIDEO_FB_ALWAYS
#error "picoNeoGeo needs a display with a framebuffer: HDMI through HSTX, or the Touch Deck LCD"
#endif

// The clock: 384 MHz, or 504 MHz with Overclock on in the settings (as in
// pico-snesPlus). pico_shared keeps the choice in FlashParams: the menu warns,
// writes it and restarts, and setClocksAndStartStdio() sets the flash, PSRAM
// and HDMI clocks from the clock.
// 384 MHz at 1.35 V: 8 x 48 MHz, so USB runs from PLL_SYS and PLL_USB is the
// 126 MHz HSTX clock.
// 504 MHz at 1.70 V: HSTX is clk_sys / 4, flash 84 MHz, PSRAM 126 MHz; about
// 22% less time a frame on core0 (Metal Slug 2 in busy play: 59.7 drawn
// frames a second against 49.5). 1.70 V is what pico-snesPlus uses at 504 MHz
// on the Fruit Jam: at 1.60 V the Neo-Geo crashed after 18 s (core1 read a
// valid instruction as undefined, 2026-12-11), as pico-snesPlus notes for
// heavy scenes below 1.70 V; 480 MHz at 1.50 V failed within a second.
// 1.70 V is far above the RP2350's rating and can damage the chip.
#define NG_CLOCKFREQ_KHZ 384000
#define NG_VOLTAGE VREG_VOLTAGE_1_35
#define NG_OVERCLOCK_KHZ 504000
#define NG_OVERCLOCK_VOLTAGE VREG_VOLTAGE_1_70

// Must be a power of two (util::RingBuffer asserts it). It holds the audio
// cushion (see pushAudio()) plus a whole frame of 735 samples. The I2S ring of
// pico_shared is given the same size in CMakeLists.txt.
#define AUDIOBUFFERSIZE 2048

// The picture's place on the 320x240 canvas
#define PIC_Y ((SCREENHEIGHT - NG_H) / 2)

#define SAMPLERATE 44100
#define SAMPLES_PER_FRAME (SAMPLERATE / 60) // 735

#define ROMROOT "/roms/neogeo"
#define BIOSDIR "/bios" // the BIOSes, looked for here first
// pico_shared's settings are shared by the arcade games, and with them
// settings.currentDir, which they keep at /roms/arcade
#define ARCADEROOT "/roms/arcade"
#define SAVEDIR GAMESAVEDIR "/NEOGEO" // the game chosen last
#define LASTSET_FILE SAVEDIR "/LASTSET.TXT"

// The list of games never starts one by itself (0): a game not in flash yet
// is copied there first, which takes up to a minute and a half.
#define CHOOSER_TIMEOUT_FRAMES 0

// 1: print the time spent per part of a frame over the serial console every
// 5 seconds. For measuring a board.
#ifndef NG_DIAG_BLACK
#define NG_DIAG_BLACK 0
#endif
// 1 (CMake NG_FPS_LOG, without NG_FRAME_STATS): the normal build, which
// prints only a line about the frame rate every 5 seconds, so that SRAM is
// laid out as in the normal build (the Z80's hot pages, the rows fetched).
#ifndef NG_FPS_LOG
#define NG_FPS_LOG 0
#endif
#ifndef NG_FRAME_STATS
#define NG_FRAME_STATS 0
#endif

// Output gains in Q8 (256 = unity). The I2S DAC drives the amplifier or
// headphones directly and gets a quarter, as in pico-galagino.
#ifndef DVI_AUDIO_GAIN_Q8
#define DVI_AUDIO_GAIN_Q8 256
#endif
#ifndef EXT_AUDIO_GAIN_Q8
#define EXT_AUDIO_GAIN_Q8 64
#endif

static bool audioPending = false; // core0's sound (see makeSound()) is made, not pushed yet

// The YM2610's sound on core1: core1 only feeds the display from DMA
// interrupts and runs a background task in between (pico_shared's
// video_output_set_background_task), so the synthesis runs there, a frame at
// a time, from the register writes of the frame core0 ran.
extern "C" void video_output_set_background_task(void (*task)(void));

// What the board is showing.
enum class State
{
    NoGames, // no SD card, no BIOS, no complete game, or no PSRAM: what is missing
    Chooser, // the list of games
    Game,    // a game is running
    Failed,  // a game could not be started: the reason, until a button
};
static State state = State::NoGames;

static bool sdOk = false;
static bool biosOk = false;
static bool arcadeMode = false; // the UniBIOS's mode chosen in the settings: arcade, else console
static int uniRegion = 2;       // and its region, in its codes: 0 Japan, 1 USA, 2 Europe
static bool mvsLoaded = false;  // the MVS runs (arcade mode with sfix and sm1), else the AES
static int running = -1; // the game running: an index into games[]
static bool showSettings = false;
static uint32_t fps = 0;
static uint64_t lastFrameUs = 0;

// ---------------------------------------------------------------------------
// Settings menu wiring.
//
// Positional, indexed by MenuSettingsIndex - append only, never reorder.
// 1 = shown, 0 = hidden, -1 = never shown. 0 and -1 differ only for Exit, Save/
// Restore state and Reset, which the in-game menu shows unless they are -1.
// C++ designated initializers may not skip members, so every entry up to the
// last one used is listed.
//
// Two tables: with more than one game on the card "Quit game" returns to the
// list; with one there is nothing to quit to.
// ---------------------------------------------------------------------------
#define NG_VISIBILITY(canQuit)                                                            \
    {                                                                                     \
        [MOPT_EXIT_GAME] = (canQuit) ? 1 : -1, /* back to the list */                     \
        [MOPT_RESET_GAME] = 1,                                                            \
        [MOPT_REBOOT_TO_LOADER] = BOOTLOADER_BUILD, /* the bootloader's picker */         \
        [MOPT_SAVE_RESTORE_STATE] = -1,             /* no save states */                  \
        [MOPT_SCREENMODE] = 1,                                                            \
        [MOPT_SCANLINES] = 0, /* covered by the screen modes */                           \
        [MOPT_SCANLINE_TYPE] = 1,                                                         \
        [MOPT_FPS_OVERLAY] = 1,                                                           \
        [MOPT_AUDIO_ENABLE] = 1,                                                          \
        [MOPT_FRAMESKIP] = 0,                                                             \
        [MOPT_DISPLAY_MODE] = ENABLEDVI,                                                  \
        [MOPT_EXTERNAL_AUDIO] = EXT_AUDIO_IS_ENABLED,                                     \
        [MOPT_FONT_COLOR] = 0,                                                            \
        [MOPT_FONT_BACK_COLOR] = 0,                                                       \
        [MOPT_FRUITJAM_VUMETER] = ENABLE_VU_METER,                                        \
        [MOPT_VOLUME_CONTROL] = FRENS_VOLUME_CONTROL,                                     \
        [MOPT_DMG_PALETTE] = 0,            /* Game Boy */                                 \
        [MOPT_BORDER_MODE] = 0,            /* Game Boy */                                 \
        [MOPT_RAPID_FIRE_ON_A] = 0,                                                       \
        [MOPT_RAPID_FIRE_ON_B] = 0,                                                       \
        [MOPT_AUTO_INSERT_FDS_DISK_A] = 0, /* Famicom Disk System */                      \
        [MOPT_AUTO_SWAP_FDS_DISK] = 0,     /* Famicom Disk System */                      \
        [MOPT_FDS_DISK_SWAP] = 0,          /* Famicom Disk System */                      \
        [MOPT_OVERCLOCK] = 2, /* 504 MHz (see above); in-game: a restart loses only play */ \
        [MOPT_FM_AUDIO] = 0,               /* Master System YM2413 */                     \
        [MOPT_ENTER_BOOTSEL_MODE] = 1,                                                    \
        [MOPT_CONTROLLER_TEST] = 1,                                                       \
        [MOPT_RECENT_GAMES] = 0,  /* ROM browser only */                                  \
        [MOPT_USB_DRIVE_MODE] = 0, /* shown regardless: FRENS_FORCE_USB_MSC_IN_SETTINGS */ \
        [MOPT_CASSETTE] = 0,      /* TI-99/4A */                                          \
        [MOPT_DISK] = 0,          /* TI-99/4A */                                          \
        [MOPT_SERIAL_KEYBOARD] = 0, /* TI-99/4A */                                        \
        [MOPT_SPRITE_LIMIT] = 0,  /* NES */                                               \
        [MOPT_MENU_OVERSCAN] = 0, /* shown regardless: listed below the menu colors */    \
        [MOPT_GENESIS_PAD] = 0,   /* Genesis */                                           \
        [MOPT_NES_PALETTE] = 0,   /* NES */                                               \
        [MOPT_BUTTON_LAYOUT] = 0, /* NES */                                               \
        [MOPT_TATE_MODE] = 0,     /* no vertical games */                                 \
        [MOPT_DISABLE_PSRAM] = 0, /* the games need PSRAM */                              \
    }

int8_t g_settings_visibility_tm_quit[MOPT_COUNT] = NG_VISIBILITY(1);
int8_t g_settings_visibility_tm[MOPT_COUNT] = NG_VISIBILITY(0);

// The 8:7 modes stretch NES pixels; only the 1:1 modes are offered.
const uint8_t g_available_screen_modes_ct[] = {
    0, // SCANLINE_8_7
    0, // NOSCANLINE_8_7
    1, // SCANLINE_1_1
    1, // NOSCANLINE_1_1
};

// ---------------------------------------------------------------------------
// Framebuffer access: pico_shared's 320x240 RGB555 canvas, each row on two
// of the display's lines.
// ---------------------------------------------------------------------------
static inline uint16_t *fbLine(int line)
{
    return Frens::Video::fbLine(line);
}

static inline uint16_t rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return FRENS_RGB(r, g, b);
}

// ---------------------------------------------------------------------------
// Text on the framebuffer, for the list of games, the error screens and the
// FPS overlay. pico_shared's putText() only works inside its own menus, but
// the 8x8 font is exported.
// ---------------------------------------------------------------------------
static void screenClear(uint16_t bg)
{
    for (int y = 0; y < SCREENHEIGHT; y++)
    {
        uint16_t *dst = fbLine(y);
        for (int x = 0; x < SCREENWIDTH; x++)
            dst[x] = bg;
    }
}

// col/row in 8x8 cells of the canvas (40x30); col < 0 centres the text.
static void screenText(int col, int row, const char *s, uint16_t fg, uint16_t bg)
{
    const int cols = SCREENWIDTH / FONT_CHAR_WIDTH;
    const int len = (int)strlen(s);
    if (col < 0)
        col = (len < cols) ? (cols - len) / 2 : 0;
    for (int i = 0; i < len && col + i < cols; i++)
    {
        char c = s[i];
        if (c < FONT_FIRST_ASCII || c >= FONT_FIRST_ASCII + FONT_N_CHARS)
            c = ' ';
        for (int line = 0; line < FONT_CHAR_HEIGHT; line++)
        {
            uint16_t *dst = fbLine(row * FONT_CHAR_HEIGHT + line) + (col + i) * FONT_CHAR_WIDTH;
            // leftmost pixel in the low bit
            char slice = getcharslicefrom8x8font(c, line);
            for (int bit = 0; bit < FONT_CHAR_WIDTH; bit++, slice >>= 1)
                *dst++ = (slice & 1) ? fg : bg;
        }
    }
}

#define SCR_BG rgb(0, 0, 0)
#define SCR_FG rgb(200, 200, 200)
#define SCR_HI rgb(255, 64, 64)
#define SCR_FILE rgb(255, 255, 255)
#define SCR_TIP rgb(255, 200, 0)

// ---------------------------------------------------------------------------
// The games on the card, in ROMROOT: a folder named after a MAME set of
// ng_games.h holding Darksoft's files, a NeoSD .neo file, or a MAME set - its
// zip, or its files unpacked into a folder named after it (ngmame.h). The
// game starts from its optimized copy (<SET>.NGO, ngo.h), in its folder or
// beside its file, made the first time it is started and again when its
// files change; a folder with only the copy is a game too.
// ---------------------------------------------------------------------------
enum Region
{
    R_P,  // the 68000's program
    R_M1, // the Z80's
    R_S,  // the fix layer's tiles
    R_C,  // the sprites' graphics
    R_VA, // ADPCM-A samples
    R_VB, // ADPCM-B samples (most games: none, those of A)
    R_COUNT
};
static_assert((int)R_P == NGO_P && (int)R_M1 == NGO_M1 && (int)R_S == NGO_S && (int)R_C == NGO_C &&
                  (int)R_VA == NGO_VA && (int)R_VB == NGO_VB && (int)R_COUNT == NGO_REGIONS,
              "the regions are the optimized copy's");
static const char *const *const regionFile = ngo_source;
static const char *const regionName[R_COUNT] = {"program", "Z80 program", "fix layer", "graphics", "samples",
                                                "samples B"};

// Where a game's data is; when a set is there twice, the lower one is listed.
enum GameSrc : uint8_t
{
    SRC_DARKSOFT, // a folder of Darksoft's files (or, ngoOnly, only the copy)
    SRC_MAMEDIR,  // a folder of MAME's files
    SRC_NEO,      // a .neo file
    SRC_ZIP,      // a MAME zip: its own, or for a merged set's clone its parent's
};

#define MAX_GAMES 256
struct Game
{
    int16_t id;              // ng_games[], -1: a folder the table does not know
    char folder[24];         // its folder in ROMROOT (a Darksoft name may be a
                             // short form of the MAME name: ng_game_aliases)
    uint32_t size[R_COUNT];  // 0: no such file (R_VB only)
    uint32_t stamp[R_COUNT]; // the files' FAT date and time
    bool ngoOnly;            // no Darksoft files, only the optimized copy
    bool fromIndex;          // listed from the scan's index: looked at again when started
    int16_t pic;             // its carousel picture: 0 not looked for, 1 there, -1 none
    char title[61];          // what the list shows (gameTitle())
    char sub[19];            // year and maker, or for another version the folder
    char neo[80];            // a .neo file or a zip in ROMROOT instead of a folder; "": a folder
    GameSrc src;
    uint32_t vbSplit; // a Darksoft folder without vromb0: V-B from here in vroma0 (ngo_vb_split()), 0: none
    uint32_t p1Ofs;   // a Darksoft folder with prom1: the program from here in it (prom's size), 0: none
    uint32_t neoOfs[R_COUNT]; // its regions in that file
    bool cd;                  // a Neo Geo CD disc (scanDiscs()): discPath[disc]; folder a hash of it
    uint8_t disc;
};
static Game *games = nullptr; // MAX_GAMES of them, in PSRAM
static int ngames = 0;

static const char *gameTitle(int g)
{
    return games[g].title;
}

// The title and the line under it, set once at the scan. MAME's title up to
// its other names (" / "), which the carousel's three lines of 20 would cut;
// an unknown folder shows its name. Under it the year and the maker, for a
// clone the year and its folder: the versions of a game share its title.
static void gameNames(Game &g)
{
    if (g.id < 0)
    {
        snprintf(g.title, sizeof(g.title), "%s", g.folder);
        g.sub[0] = 0;
        return;
    }
    const ng_game_t &e = ng_games[g.id];
    const char *alt = strstr(e.title, " / ");
    snprintf(g.title, sizeof(g.title), "%.*s", alt ? (int)(alt - e.title) : (int)strlen(e.title), e.title);
    const char *by = e.parent >= 0 ? g.folder : e.maker;
    const char *cut = strstr(by, " / ");
    snprintf(g.sub, sizeof(g.sub), "%u %.*s", (unsigned)e.year, cut ? (int)(cut - by) : (int)strlen(by), by);
}

// The game's folder, also its name in LASTSET.TXT and the optimized copy
static const char *gameSet(int g)
{
    return games[g].folder;
}

static void gameDir(int g, char *buf, size_t n)
{
    snprintf(buf, n, ROMROOT "/%s", gameSet(g));
}

// the game's optimized copy: in its folder, or for a .neo file beside it
static void ngoPath(int g, char *buf, size_t n)
{
    if (games[g].neo[0])
        snprintf(buf, n, ROMROOT "/%s.NGO", gameSet(g));
    else
        snprintf(buf, n, ROMROOT "/%s/%s.NGO", gameSet(g), gameSet(g));
}

static uint32_t gameBytes(int g)
{
    uint32_t t = 0;
    for (int r = 0; r < R_COUNT; r++)
        t += games[g].size[r];
    return t;
}

// A folder's game: by its MAME name, or Darksoft's short form of it
static int findSet(const char *name)
{
    for (int i = 0; i < NG_GAME_COUNT; i++)
        if (strcasecmp(name, ng_games[i].name) == 0)
            return i;
    for (int i = 0; i < NG_ALIAS_COUNT; i++)
        if (strcasecmp(name, ng_game_aliases[i].folder) == 0)
            return ng_game_aliases[i].game;
    return -1;
}

// The sizes as the machine takes them: the program in 64 KB pieces, the Z80's
// a power of two (ng_start()).
static bool sizesOk(const uint32_t *size)
{
    return size[R_P] >= 0x10000 && !(size[R_P] & 0xffff) && size[R_M1] >= 0x10000 && !(size[R_M1] & (size[R_M1] - 1)) &&
           size[R_C] >= 0x80 && size[R_S] && size[R_VA];
}

// A folder's files, from one pass over it: each lookup of a name reads the
// folder, and ROMROOT up to it, from its start (a card with hundreds of
// folders took several milliseconds a lookup, seven lookups a game).
struct FolderFiles
{
    uint32_t size[R_COUNT], stamp[R_COUNT]; // Darksoft's files, 0: not there
    uint32_t p1Size, p1Stamp;               // prom1
    bool romsetXml;                         // its own romset.xml
    bool ngo;                               // the optimized copy, <set>.NGO
    int others;                             // the files that are not the copy nor romset.xml
};

static bool listFolder(const char *set, FolderFiles *ff)
{
    memset(ff, 0, sizeof(*ff));
    char path[64], copy[32];
    snprintf(path, sizeof(path), ROMROOT "/%s", set);
    snprintf(copy, sizeof(copy), "%s.NGO", set);
    DIR *d = (DIR *)Frens::f_malloc(sizeof(DIR));
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    const bool ok = d && fno && f_opendir(d, path) == FR_OK;
    if (ok)
    {
        while (f_readdir(d, fno) == FR_OK && fno->fname[0])
        {
            if (fno->fattrib & AM_DIR)
                continue;
            const uint32_t stamp = ((uint32_t)fno->fdate << 16) | fno->ftime;
            if (strcasecmp(fno->fname, copy) == 0)
            {
                ff->ngo = true;
                continue;
            }
            if (strcasecmp(fno->fname, "romset.xml") == 0)
            {
                ff->romsetXml = true; // its names, not one of its files
                continue;
            }
            ff->others++;
            for (int r = 0; r < R_COUNT; r++)
                if (strcasecmp(fno->fname, regionFile[r]) == 0)
                {
                    ff->size[r] = (uint32_t)fno->fsize;
                    ff->stamp[r] = stamp;
                }
            if (strcasecmp(fno->fname, NGO_PROM1) == 0)
            {
                ff->p1Size = (uint32_t)fno->fsize;
                ff->p1Stamp = stamp;
            }
        }
        f_closedir(d);
    }
    Frens::f_free(fno);
    Frens::f_free(d);
    return ok;
}

// A folder with only the optimized copy: its header whole.
static bool probeNgo(const char *set, Game *g)
{
    char path[80];
    snprintf(path, sizeof(path), ROMROOT "/%s/%s.NGO", set, set);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    ngo_header_t *h = (ngo_header_t *)Frens::f_malloc(sizeof(ngo_header_t));
    UINT br = 0;
    bool ok = fil && h && f_open(fil, path, FA_READ) == FR_OK;
    if (ok)
    {
        ok = f_read(fil, h, sizeof(*h), &br) == FR_OK && br == sizeof(*h) && ngo_check(h) && f_size(fil) >= h->total &&
             strcasecmp(h->set, set) == 0;
        f_close(fil);
    }
    if (ok)
        for (int r = 0; r < R_COUNT; r++)
        {
            g->size[r] = h->size[r];
            g->stamp[r] = h->src_stamp[r];
        }
    ok = ok && sizesOk(g->size);
    Frens::f_free(h);
    Frens::f_free(fil);
    return ok;
}

// A small text file whole, NUL-terminated (f_malloc'd), or nullptr
static char *readText(const char *path, uint32_t max)
{
    FIL *f = (FIL *)Frens::f_malloc(sizeof(FIL));
    char *t = nullptr;
    if (f && f_open(f, path, FA_READ) == FR_OK)
    {
        const uint32_t n = (uint32_t)f_size(f);
        UINT br = 0;
        if (n <= max && (t = (char *)Frens::f_malloc(n + 1)) != nullptr)
        {
            if (f_read(f, t, n, &br) == FR_OK && br == n)
                t[n] = 0;
            else
            {
                Frens::f_free(t);
                t = nullptr;
            }
        }
        f_close(f);
    }
    Frens::f_free(f);
    return t;
}

// MiSTer's romsets.xml in ROMROOT, for folders the table does not know:
// read once a scan, when one is met (freed at the scan's end)
static char *romsetsList;
static bool romsetsTried;

// The title, year and maker of a game the table does not know, from its
// romset.xml entry rs (none: nullptr)
static void romsetNames(Game *g, const ngo_romset_t *rs)
{
    if (g->id < 0 && rs && rs->title[0])
    {
        snprintf(g->title, sizeof(g->title), "%s", rs->title);
        snprintf(g->sub, sizeof(g->sub), "%s %s", rs->year, rs->maker);
    }
}

// A Darksoft (or MiSTer) folder without vromb0 whose vroma0 holds V-B too:
// the split (ngo_vb_split()) by the table, the folder's own romset.xml, or
// MiSTer's romsets.xml. A folder the table does not know takes its title,
// year and maker from either.
static void darksoftSplit(const char *set, Game *g, bool ownXml)
{
    char path[64];
    snprintf(path, sizeof(path), ROMROOT "/%s/romset.xml", set);
    ngo_romset_t *own = (ngo_romset_t *)Frens::f_malloc(sizeof(ngo_romset_t) * 2);
    if (!own)
        return;
    ngo_romset_t *list = own + 1;
    char *x = ownXml ? readText(path, 16 * 1024) : nullptr;
    const bool hasOwn = x && ngo_romset(x, nullptr, own);
    Frens::f_free(x);
    bool hasList = false;
    if (g->id < 0 && !hasOwn)
    {
        if (!romsetsTried)
        {
            romsetsTried = true;
            romsetsList = readText(ROMROOT "/romsets.xml", 256 * 1024);
        }
        hasList = romsetsList && ngo_romset(romsetsList, set, list);
    }
    const uint32_t kb = g->id >= 0 ? ng_games[g->id].vb_kb : 0;
    if ((g->vbSplit = ngo_vb_split(g->size, kb, hasOwn ? own : nullptr, hasList ? list : nullptr)) != 0)
        g->stamp[R_VB] = g->stamp[R_VA];
    romsetNames(g, hasOwn ? own : hasList ? list : nullptr);
    Frens::f_free(own);
}

// A folder with only the optimized copy of a game the table does not know:
// its title, year and maker from the folder's romset.xml, which ngoTool
// writes beside the copy
static void copyNames(Game *g)
{
    if (g->id >= 0)
        return;
    char path[64];
    snprintf(path, sizeof(path), ROMROOT "/%s/romset.xml", g->folder);
    ngo_romset_t *rs = (ngo_romset_t *)Frens::f_malloc(sizeof(ngo_romset_t));
    char *x = rs ? readText(path, 16 * 1024) : nullptr;
    if (x && ngo_romset(x, nullptr, rs))
        romsetNames(g, rs);
    Frens::f_free(x);
    Frens::f_free(rs);
}

// A folder's Darksoft files (listFolder()): all there, the sizes as the
// machine takes them.
static bool probeGame(const char *set, Game *g, const FolderFiles &ff)
{
    bool ok = true;
    for (int r = 0; r < R_COUNT; r++)
    {
        g->size[r] = ff.size[r];
        g->stamp[r] = ff.size[r] ? ff.stamp[r] : 0;
        if (!ff.size[r] && r != R_VB)
            ok = false;
    }
    // the program's rest in prom1, after prom (Darksoft's SMA and PVC games)
    const int prot = g->id >= 0 ? ng_protection(ng_machine_names[ng_games[g->id].machine]) : NG_PROT_NONE;
    if (ok && prot >= NG_PROT_SMA_KOF99 && ff.p1Size)
    {
        g->p1Ofs = g->size[R_P];
        g->size[R_P] += ff.p1Size;
        g->stamp[R_P] ^= ff.p1Stamp;
    }
    if (ok && !g->size[R_VB])
        darksoftSplit(set, g, ff.romsetXml);
    return ok && sizesOk(g->size);
}

// ---------------------------------------------------------------------------
// MAME's sets (ngmame.h): the card through FatFs. Its buffers in PSRAM.
// ---------------------------------------------------------------------------
static void *psramAlloc(uint32_t size);
static void psramFree(void *p);
static bool hasWord(const char *name, const char *word);

#define NGM_HANDLES (NGM_STREAMS + 2)
static FIL *ngmFil[NGM_HANDLES];

// The scan's: ROMROOT's entries, read once (each lookup of a name reads the
// directory from its start: a card with hundreds of zips took 20-50 ms a zip
// to stat, open and look for a parent). ngmKnown: the zip being probed, its
// size and date without a lookup.
struct RootEntry
{
    char name[sizeof(Game::neo)];
    uint32_t size, stamp;
    bool dir;
};
#define MAX_ROOT_ENTRIES 1024
static RootEntry *rootList;
static int rootCount;
static const FILINFO *ngmKnown;

static bool rootHas(const char *name, bool dir)
{
    for (int i = 0; i < rootCount; i++)
        if (rootList[i].dir == dir && strcasecmp(rootList[i].name, name) == 0)
            return true;
    return false;
}

static int ngmOpen(void *, const char *path, uint32_t *size, uint32_t *stamp)
{
    for (int i = 0; i < NGM_HANDLES; i++)
        if (!ngmFil[i])
        {
            const bool known = ngmKnown && strncmp(path, ROMROOT "/", sizeof(ROMROOT)) == 0 &&
                               strcmp(path + sizeof(ROMROOT), ngmKnown->fname) == 0;
            FILINFO *fno = known ? nullptr : (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
            FIL *f = (FIL *)Frens::f_malloc(sizeof(FIL));
            const FILINFO *info = known ? ngmKnown : fno;
            const bool ok = info && f && (known || f_stat(path, fno) == FR_OK) && !(info->fattrib & AM_DIR) &&
                            f_open(f, path, FA_READ) == FR_OK;
            if (ok)
            {
                *size = (uint32_t)info->fsize;
                *stamp = ((uint32_t)info->fdate << 16) | info->ftime;
                ngmFil[i] = f;
            }
            else
                Frens::f_free(f);
            Frens::f_free(fno);
            return ok ? i : -1;
        }
    return -1;
}

static int ngmRead(void *, int h, uint32_t ofs, void *buf, uint32_t n)
{
    FIL *f = ngmFil[h];
    UINT br = 0;
    // each file read on from where it is: no seek (FatFs walks a file's
    // clusters from its start to seek back)
    return (f_tell(f) == ofs || f_lseek(f, ofs) == FR_OK) && f_read(f, buf, n, &br) == FR_OK && br == n;
}

static void ngmClose(void *, int h)
{
    f_close(ngmFil[h]);
    Frens::f_free(ngmFil[h]);
    ngmFil[h] = nullptr;
}

static int ngmList(void *, const char *dir, void (*each)(void *, const char *, uint32_t, uint32_t), void *arg)
{
    DIR *d = (DIR *)Frens::f_malloc(sizeof(DIR));
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    const bool ok = d && fno && f_opendir(d, dir) == FR_OK;
    if (ok)
    {
        while (f_readdir(d, fno) == FR_OK && fno->fname[0])
            if (!(fno->fattrib & AM_DIR))
                each(arg, fno->fname, (uint32_t)fno->fsize, ((uint32_t)fno->fdate << 16) | fno->ftime);
        f_closedir(d);
    }
    Frens::f_free(fno);
    Frens::f_free(d);
    return ok;
}

static void *ngmAlloc(uint32_t n)
{
    return psramAlloc(n);
}

static const ngm_fs_t ngmFs = {nullptr, ngmOpen, ngmRead, ngmClose, ngmList, ngmAlloc, psramFree};

// A MAME set's places: its zip (for a merged set's clone its parent's) or
// its folder, then its parent's zip or folder when the card has one.
static int mameWhere(const Game &g, char (*buf)[96], const char **where)
{
    int n = 0;
    snprintf(buf[n], 96, ROMROOT "/%s", g.src == SRC_ZIP ? g.neo : g.folder);
    where[n] = buf[n];
    n++;
    if (g.id < 0 || ng_games[g.id].parent < 0)
        return n;
    const char *pn = ng_games[ng_games[g.id].parent].name;
    FILINFO *fno = rootList ? nullptr : (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    // during the scan from its list of ROMROOT, else from the card
    auto has = [&](bool dir) {
        if (rootList)
            return rootHas(buf[n] + sizeof(ROMROOT), dir);
        return fno && f_stat(buf[n], fno) == FR_OK && !(fno->fattrib & AM_DIR) == !dir;
    };
    snprintf(buf[n], 96, ROMROOT "/%s.zip", pn);
    bool there = strcasecmp(buf[n], buf[0]) != 0 && has(false);
    if (!there)
    {
        snprintf(buf[n], 96, ROMROOT "/%s", pn);
        there = has(true);
    }
    Frens::f_free(fno);
    if (there)
    {
        where[n] = buf[n];
        n++;
    }
    return n;
}

// g's MAME set (ngm_open()); probe: only whether its files are there
static ngm_t *mameOpen(const Game &g, bool probe, char *err, size_t errLen)
{
    char buf[2][96];
    const char *where[2];
    const int n = mameWhere(g, buf, where);
    const int count = g.id >= 0 ? ng_games[g.id].mame_count : 0;
    // an encrypted set (no steps in the table) is refused by name, not read
    // by its files' usual names (as tools/ngotool)
    const int kind = g.id < 0                                ? NG_MAME_NONE
                     : count                                  ? ng_games[g.id].mame
                     : ng_games[g.id].mame == NG_MAME_LATER ? NG_MAME_LATER
                                                              : NG_MAME_NONE;
    return ngm_open(&ngmFs, count ? ng_games[g.id].mame_first : 0, count, kind, where, n, probe, err,
                    (uint32_t)errLen);
}

// A MAME set (g's src, folder, neo and id set): its files all there, its
// sizes as the machine takes them. A set the table does not have takes its
// name from its neogeo.xml, and the title, year and maker as well, else its
// folder's or zip's name (a homebrew set: the title shows the name); a
// folder keeps its own name, the path to its files and its copy. err: why
// not. keep: the set left open there (when it is one).
static bool probeMame(Game *g, char *err, size_t errLen, ngm_t **keep = nullptr)
{
    ngm_t *m = mameOpen(*g, true, err, errLen);
    if (!m)
        return false;
    ngm_sizes(m, g->size, g->stamp);
    if (g->id < 0 && ngm_name(m)[0])
    {
        g->id = (int16_t)findSet(ngm_name(m));
        if (g->src == SRC_ZIP) // MAME's name, not its publisher's (ng_game_aliases)
            snprintf(g->folder, sizeof(g->folder), "%s", g->id >= 0 ? ng_games[g->id].name : ngm_name(m));
    }
    gameNames(*g);
    if (g->id < 0 && ngm_title(m)[0])
    {
        const char *alt = strstr(ngm_title(m), " / ");
        snprintf(g->title, sizeof(g->title), "%.*s", alt ? (int)(alt - ngm_title(m)) : (int)strlen(ngm_title(m)),
                 ngm_title(m));
        snprintf(g->sub, sizeof(g->sub), "%s %s", ngm_year(m), ngm_maker(m));
    }
    // the copy's header holds 15 letters of the set's name
    bool ok = true;
    if (!g->folder[0])
        ok = snprintf(err, errLen, "no set name: name it after its set (letters, digits and _, 15 at most)") < 0;
    else if (strlen(g->folder) > 15)
        ok = snprintf(err, errLen, "the %s name %s is too long (15 letters at most)",
                      g->src == SRC_MAMEDIR ? "folder's" : "set's", g->folder) < 0;
    else if (!sizesOk(g->size))
        ok = snprintf(err, errLen, "too large for this board") < 0;
    if (ok && keep)
        *keep = m;
    else
        ngm_close(m);
    return ok;
}

// The games a zip of ROMROOT holds: a MAME set, known by the zip's name, its
// neogeo.xml or its files' names, and in a merged set's zip its clones too.
// neogeo.zip and the BIOS zips are not games.
static void addGame();
static uint32_t zipsProbed, zipProbeUs; // the scan's (its summary line)
// A name as MAME names its sets: letters, digits and _, 15 at most (the
// copy's header holds 15)
static bool setLikeName(const char *s)
{
    size_t n = 0;
    for (; s[n]; n++)
        if (!isalnum((unsigned char)s[n]) && s[n] != '_')
            return false;
    return n && n <= 15;
}

static void probeZip(const FILINFO *fno)
{
    const size_t len = strlen(fno->fname);
    if (len < 5 || strcasecmp(fno->fname + len - 4, ".zip") != 0 || strcasecmp(fno->fname, "neogeo.zip") == 0 ||
        hasWord(fno->fname, "bios"))
        return;
    if (len >= sizeof(Game::neo))
    {
        printf("%s: the name is too long\n", fno->fname);
        return;
    }
    Game &g = games[ngames];
    memset(&g, 0, sizeof(g));
    g.src = SRC_ZIP;
    g.pic = -1;
    strcpy(g.neo, fno->fname);
    if (len - 4 < sizeof(g.folder))
        snprintf(g.folder, sizeof(g.folder), "%.*s", (int)(len - 4), fno->fname);
    g.id = (int16_t)(g.folder[0] ? findSet(g.folder) : -1);
    if (g.id >= 0)
        strcpy(g.folder, ng_games[g.id].name); // MAME's name, not Darksoft's short form
    else if (setLikeName(g.folder))
        for (char *c = g.folder; *c; c++) // a homebrew zip's name (its neogeo.xml's wins)
            *c = (char)tolower((unsigned char)*c);
    else
        g.folder[0] = 0; // from its neogeo.xml, else none
    char err[96];
    ngm_t *m = nullptr;
    const uint64_t t0 = Frens::time_us();
    zipsProbed++;
    ngmKnown = fno;
    const bool found = probeMame(&g, err, sizeof(err), &m);
    ngmKnown = nullptr;
    if (!found)
    {
        zipProbeUs += (uint32_t)(Frens::time_us() - t0);
        printf("%s: %s\n", fno->fname, err);
        return;
    }
    const int parent = g.id;
    addGame();
    // a merged zip: the clones it holds
    for (int c = 0; parent >= 0 && c < NG_GAME_COUNT && ngames < MAX_GAMES; c++)
    {
        const ng_game_t &e = ng_games[c];
        if (e.parent != parent || !e.mame_count || !ngm_holds(m, e.mame_first, e.mame_count))
            continue;
        Game &k = games[ngames];
        memset(&k, 0, sizeof(k));
        k.src = SRC_ZIP;
        k.pic = -1;
        k.id = (int16_t)c;
        strcpy(k.neo, fno->fname);
        snprintf(k.folder, sizeof(k.folder), "%s", e.name);
        if (probeMame(&k, err, sizeof(err)))
            addGame();
        else
            printf("%s: %s: %s\n", fno->fname, e.name, err);
    }
    ngm_close(m);
    zipProbeUs += (uint32_t)(Frens::time_us() - t0);
}

// A NeoSD .neo file: its header (a Neo Geo CD's .neo is not a cartridge),
// its set's name from its own name, the sizes as the machine takes them.
// MAME's table names the game; one it does not know shows the header's name.
static bool probeNeo(const FILINFO *fno, Game *g)
{
    const size_t len = strlen(fno->fname);
    if (len < 5 || strcasecmp(fno->fname + len - 4, ".neo") != 0)
        return false;
    if (len >= sizeof(g->neo))
    {
        printf("%s: the name is too long\n", fno->fname);
        return false;
    }
    memset(g, 0, sizeof(*g));
    neo_set_name(fno->fname, g->folder, 16); // as long as the copy's header takes
    if (!g->folder[0])
        return false;
    char path[sizeof(g->neo) + 16];
    snprintf(path, sizeof(path), ROMROOT "/%s", fno->fname);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    uint8_t *hdr = (uint8_t *)Frens::f_malloc(128);
    neo_info_t *info = (neo_info_t *)Frens::f_malloc(sizeof(neo_info_t));
    UINT br = 0;
    bool ok = fil && hdr && info && f_open(fil, path, FA_READ) == FR_OK;
    if (ok)
    {
        ok = f_read(fil, hdr, 128, &br) == FR_OK && br == 128 && neo_parse(hdr, (uint32_t)fno->fsize, info);
        f_close(fil);
    }
    if (ok)
    {
        strcpy(g->neo, fno->fname);
        g->src = SRC_NEO;
        g->id = (int16_t)findSet(g->folder);
        g->pic = -1;
        for (int r = 0; r < R_COUNT; r++)
        {
            g->size[r] = info->size[r];
            g->neoOfs[r] = info->ofs[r];
            g->stamp[r] = info->size[r] ? ((uint32_t)fno->fdate << 16) | fno->ftime : 0;
        }
        gameNames(*g);
        if (g->id < 0 && info->name[0])
        {
            snprintf(g->title, sizeof(g->title), "%s", info->name);
            snprintf(g->sub, sizeof(g->sub), "%lu %s", (unsigned long)info->year, info->maker);
        }
        ok = sizesOk(g->size);
    }
    Frens::f_free(info);
    Frens::f_free(hdr);
    Frens::f_free(fil);
    return ok;
}

// ---------------------------------------------------------------------------
// The scan's index, SAVEDIR/GAMES.IDX: what each entry of ROMROOT gave at the
// last scan (its games as probed, before addGame() leaves out a set listed
// twice), by the entry's name, size and date. An entry found as it was is
// not looked into again, so a card with hundreds of games is listed in a
// fraction of a second instead of several seconds. A folder's own date does
// not change when the files in it do: a game from the index is looked at
// again when it is started (recheckGame()), and a folder that gave no game is
// looked into at every scan. Made anew when the firmware changes (a hash of
// it) and when ROMROOT/romsets.xml does. Written header last: one cut short
// has none and is not used.
// ---------------------------------------------------------------------------
#define INDEX_FILE SAVEDIR "/GAMES.IDX"
#define INDEX_VERSION 1
#define INDEX_MAX_RECS (2 * MAX_GAMES)
struct IndexHead
{
    char magic[4]; // "NGIX"
    uint32_t version, ident, gameSize, keys, recs;
};
struct IndexKey
{
    char name[sizeof(Game::neo)]; // the entry of ROMROOT
    uint32_t size, stamp;
    uint16_t first, count; // its games in the records
    uint8_t dir;
    uint8_t pad[3];
};
struct ScanIndex
{
    IndexKey *keys;
    Game *recs;
    int nkeys, nrecs;
};
static ScanIndex idxOld, idxNew; // the card's (valid or none), the one being made
static bool idxFull;             // more records than INDEX_MAX_RECS: not written
static int idxCur = -1;          // idxNew's key being probed
static bool scanReplay;          // games from the index: their messages not again
static int recheckFor = -1;      // recheckGame()'s game
static bool recheckFound, recheckChanged;

static void indexFree(ScanIndex &x)
{
    Frens::f_free(x.keys);
    Frens::f_free(x.recs);
    x = ScanIndex{};
}

// The firmware's hash (its table of games and the code that probes), and
// romsets.xml's size and date
static uint32_t indexIdent()
{
    uint32_t h = 2166136261u ^ (INDEX_VERSION << 16) ^ (uint32_t)sizeof(Game);
    const uint32_t *p = (const uint32_t *)(const void *)&__flash_binary_start;
    const uint32_t *e = p + (&__flash_binary_end - &__flash_binary_start) / 4;
    for (; p < e; p++)
        h = (h ^ *p) * 16777619u;
    for (int i = 0; i < rootCount; i++)
        if (!rootList[i].dir && strcasecmp(rootList[i].name, "romsets.xml") == 0)
            h = ((h ^ rootList[i].size) * 16777619u ^ rootList[i].stamp) * 16777619u;
    return h;
}

static bool indexRead(uint32_t ident)
{
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    IndexHead h = {};
    UINT br = 0;
    bool ok = fil && f_open(fil, INDEX_FILE, FA_READ) == FR_OK;
    if (!ok)
    {
        Frens::f_free(fil);
        return false;
    }
    ok = f_read(fil, &h, sizeof(h), &br) == FR_OK && br == sizeof(h) && memcmp(h.magic, "NGIX", 4) == 0 &&
         h.version == INDEX_VERSION && h.ident == ident && h.gameSize == sizeof(Game) && h.keys <= MAX_ROOT_ENTRIES &&
         h.recs <= INDEX_MAX_RECS &&
         f_size(fil) == sizeof(h) + h.keys * sizeof(IndexKey) + h.recs * sizeof(Game);
    if (ok)
    {
        idxOld.keys = (IndexKey *)Frens::f_malloc(sizeof(IndexKey) * (h.keys ? h.keys : 1));
        idxOld.recs = (Game *)Frens::f_malloc(sizeof(Game) * (h.recs ? h.recs : 1));
        const UINT nk = h.keys * sizeof(IndexKey), nr = h.recs * sizeof(Game);
        ok = idxOld.keys && idxOld.recs && f_read(fil, idxOld.keys, nk, &br) == FR_OK && br == nk &&
             f_read(fil, idxOld.recs, nr, &br) == FR_OK && br == nr;
    }
    f_close(fil);
    Frens::f_free(fil);
    // what it holds as this firmware writes it
    for (uint32_t k = 0; ok && k < h.keys; k++)
    {
        const IndexKey &x = idxOld.keys[k];
        ok = memchr(x.name, 0, sizeof(x.name)) && (uint32_t)x.first + x.count <= h.recs;
    }
    for (uint32_t r = 0; ok && r < h.recs; r++)
    {
        const Game &g = idxOld.recs[r];
        ok = g.id >= -1 && g.id < NG_GAME_COUNT && g.src <= SRC_ZIP && memchr(g.folder, 0, sizeof(g.folder)) &&
             memchr(g.title, 0, sizeof(g.title)) && memchr(g.sub, 0, sizeof(g.sub)) && memchr(g.neo, 0, sizeof(g.neo));
    }
    if (!ok)
    {
        indexFree(idxOld);
        printf(INDEX_FILE ": not usable, made anew\n");
        return false;
    }
    idxOld.nkeys = (int)h.keys;
    idxOld.nrecs = (int)h.recs;
    return true;
}

static bool indexWrite(uint32_t ident)
{
    f_mkdir(GAMESAVEDIR);
    f_mkdir(SAVEDIR);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    IndexHead h = {};
    UINT bw = 0;
    const UINT nk = (UINT)idxNew.nkeys * sizeof(IndexKey), nr = (UINT)idxNew.nrecs * sizeof(Game);
    bool ok = fil && f_open(fil, INDEX_FILE, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
    if (ok)
    {
        ok = f_write(fil, &h, sizeof(h), &bw) == FR_OK && bw == sizeof(h) &&
             f_write(fil, idxNew.keys, nk, &bw) == FR_OK && bw == nk &&
             f_write(fil, idxNew.recs, nr, &bw) == FR_OK && bw == nr && f_sync(fil) == FR_OK;
        memcpy(h.magic, "NGIX", 4);
        h.version = INDEX_VERSION;
        h.ident = ident;
        h.gameSize = sizeof(Game);
        h.keys = (uint32_t)idxNew.nkeys;
        h.recs = (uint32_t)idxNew.nrecs;
        ok = ok && f_lseek(fil, 0) == FR_OK && f_write(fil, &h, sizeof(h), &bw) == FR_OK && bw == sizeof(h);
        ok = f_close(fil) == FR_OK && ok;
        if (!ok)
            f_unlink(INDEX_FILE);
    }
    Frens::f_free(fil);
    return ok;
}

// The card's key of an entry as it is now (in ROMROOT's order: the one after
// the last found first), or -1
static int indexFind(const RootEntry &re, int *cursor)
{
    auto same = [&](int k) {
        const IndexKey &x = idxOld.keys[k];
        return x.size == re.size && x.stamp == re.stamp && x.dir == (re.dir ? 1 : 0) && strcmp(x.name, re.name) == 0;
    };
    if (*cursor < idxOld.nkeys && same(*cursor))
        return (*cursor)++;
    for (int k = 0; k < idxOld.nkeys; k++)
        if (same(k))
        {
            *cursor = k + 1;
            return k;
        }
    return -1;
}

// games[ngames], just probed: listed, unless its set is there already. Of
// the same set the lower GameSrc is listed: Darksoft's folder, a MAME folder,
// a .neo file, a zip.
static void listGame()
{
    Game &n = games[ngames];
    for (int j = 0; j < ngames; j++)
        if (strcasecmp(games[j].folder, n.folder) == 0)
        {
            if (!scanReplay)
                printf("%s: the set %s is there already\n", n.neo[0] ? n.neo : n.folder, n.folder);
            if (n.src < games[j].src)
                games[j] = n;
            return;
        }
    ngames++;
}

// recheckGame()'s: what the entry gives now, for its game's set
static void recheckGot()
{
    const Game &n = games[ngames];
    Game &o = games[recheckFor];
    if (strcasecmp(n.folder, o.folder) != 0)
        return;
    recheckFound = true;
    const bool same = n.id == o.id && n.src == o.src && n.ngoOnly == o.ngoOnly && n.vbSplit == o.vbSplit &&
                      n.p1Ofs == o.p1Ofs && !memcmp(n.size, o.size, sizeof(n.size)) &&
                      !memcmp(n.stamp, o.stamp, sizeof(n.stamp)) && !memcmp(n.neoOfs, o.neoOfs, sizeof(n.neoOfs)) &&
                      strcmp(n.neo, o.neo) == 0;
    if (same)
        return;
    recheckChanged = true;
    o.id = n.id;
    o.src = n.src;
    o.ngoOnly = n.ngoOnly;
    o.vbSplit = n.vbSplit;
    o.p1Ofs = n.p1Ofs;
    memcpy(o.size, n.size, sizeof(o.size));
    memcpy(o.stamp, n.stamp, sizeof(o.stamp));
    memcpy(o.neoOfs, n.neoOfs, sizeof(o.neoOfs));
    strcpy(o.neo, n.neo);
}

// games[ngames], just probed: into the index being made, and listed; when
// a game is looked at again, compared instead
static void addGame()
{
    if (recheckFor >= 0)
    {
        recheckGot();
        return;
    }
    if (idxNew.keys && idxCur >= 0)
    {
        if (idxNew.nrecs < INDEX_MAX_RECS)
        {
            idxNew.recs[idxNew.nrecs++] = games[ngames];
            idxNew.keys[idxCur].count++;
        }
        else
            idxFull = true;
    }
    listGame();
}

// The games of an entry of ROMROOT (addGame() each)
static void probeEntry(FILINFO *fno)
{
    Game &g = games[ngames];
    if (!(fno->fattrib & AM_DIR))
    {
        if (probeNeo(fno, &g))
            addGame();
        else
            probeZip(fno);
        return;
    }
    // "menu": the Darksoft cartridge's own menu, not a game
    if (strlen(fno->fname) >= sizeof(Game::folder) || strcasecmp(fno->fname, "menu") == 0)
        return;
    auto fresh = [&](GameSrc src) {
        memset(&g, 0, sizeof(g));
        g.id = (int16_t)findSet(fno->fname);
        strcpy(g.folder, fno->fname);
        g.pic = -1;
        g.src = src;
        gameNames(g);
    };
    fresh(SRC_DARKSOFT);
    FolderFiles ff;
    const bool listed = listFolder(g.folder, &ff);
    if (listed && probeGame(g.folder, &g, ff))
    {
        addGame();
        return;
    }
    // MAME's files unpacked (not when there is nothing but the copy), or only
    // the copy
    char err[96] = "no files";
    fresh(SRC_MAMEDIR);
    if ((!listed || ff.others) && probeMame(&g, err, sizeof(err)))
        addGame();
    else if (fresh(SRC_DARKSOFT), (!listed || ff.ngo) && probeNgo(g.folder, &g))
    {
        g.ngoOnly = true;
        if (ff.romsetXml)
            copyNames(&g);
        addGame();
    }
    else
        printf("%s: neither Darksoft's files nor a MAME set (%s)\n", fno->fname, err);
}

static void drawLoadBar(uint32_t done, uint32_t total);

// The scan looking into the entries (the first start of a firmware, or with
// games added): a screen and a bar once it takes longer than SCAN_SCREEN_US,
// entries done of total
#define SCAN_SCREEN_US 300000
static void drawScanScreen(int done, int total, bool first)
{
    if (first)
    {
        screenClear(SCR_BG);
        screenText(-1, 11, "Looking for games", SCR_FILE, SCR_BG);
        screenText(-1, 18, "Making the list of games (the first", SCR_FG, SCR_BG); // below the bar
        screenText(-1, 19, "start only, and when games change)...", SCR_FG, SCR_BG);
    }
    drawLoadBar((uint32_t)done, (uint32_t)total);
    char line[41];
    snprintf(line, sizeof(line), "%d of %d", done, total);
    screenText(-1, 21, "                    ", SCR_FG, SCR_BG);
    screenText(-1, 21, line, SCR_FG, SCR_BG);
}

static void scanGames()
{
    const uint64_t t0 = Frens::time_us();
    ngames = 0;
    zipsProbed = zipProbeUs = 0;
    // one more than listed: room to probe and to sort in (PSRAM, not the
    // stack)
    if (!games && !(games = (Game *)Frens::f_malloc(sizeof(Game) * (MAX_GAMES + 1))))
        return;
    DIR *d = (DIR *)Frens::f_malloc(sizeof(DIR));
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    // ROMROOT's entries first (rootList), then each probed
    rootList = (RootEntry *)Frens::f_malloc(sizeof(RootEntry) * MAX_ROOT_ENTRIES);
    rootCount = 0;
    if (d && fno && rootList && f_opendir(d, ROMROOT) == FR_OK)
    {
        while (f_readdir(d, fno) == FR_OK && fno->fname[0])
        {
            if (strlen(fno->fname) >= sizeof(RootEntry::name))
                printf("%s: the name is too long\n", fno->fname);
            else if (rootCount == MAX_ROOT_ENTRIES)
            {
                printf(ROMROOT ": more than %d entries, the rest left out\n", MAX_ROOT_ENTRIES);
                break;
            }
            else
            {
                RootEntry &e = rootList[rootCount++];
                strcpy(e.name, fno->fname);
                e.size = (uint32_t)fno->fsize;
                e.stamp = ((uint32_t)fno->fdate << 16) | fno->ftime;
                e.dir = fno->fattrib & AM_DIR;
            }
        }
        f_closedir(d);
    }
    const uint64_t t1 = Frens::time_us();
    // the index: the card's, and the one made as the entries are gone through
    const uint32_t ident = indexIdent();
    const uint64_t t2 = Frens::time_us();
    const bool hadIndex = indexRead(ident);
    idxFull = false;
    idxNew.keys = (IndexKey *)Frens::f_malloc(sizeof(IndexKey) * (rootCount ? rootCount : 1));
    idxNew.recs = (Game *)Frens::f_malloc(sizeof(Game) * INDEX_MAX_RECS);
    if (!idxNew.keys || !idxNew.recs)
        indexFree(idxNew);
    const uint64_t t3 = Frens::time_us();
    // each entry's key in the card's index; entries added or gone make the
    // files that gave no game (a clone's zip without its parent's) looked into
    int16_t *oldOf = hadIndex ? (int16_t *)Frens::f_malloc(sizeof(int16_t) * (rootCount ? rootCount : 1)) : nullptr;
    int cursor = 0, kept = 0, probed = 0, replayed = 0;
    for (int i = 0; oldOf && i < rootCount; i++)
        if ((oldOf[i] = (int16_t)indexFind(rootList[i], &cursor)) >= 0)
            kept++;
    const bool entriesMoved = !oldOf || kept != rootCount || kept != idxOld.nkeys;
    bool changed = !hadIndex || (oldOf && kept != idxOld.nkeys); // (entries gone)
    bool shown = false;
    for (int i = 0; i < rootCount && ngames < MAX_GAMES; i++)
    {
        if (shown || Frens::time_us() - t3 > SCAN_SCREEN_US)
        {
            drawScanScreen(i, rootCount, !shown);
            shown = true;
        }
        const RootEntry &re = rootList[i];
        idxCur = -1;
        if (idxNew.keys)
        {
            IndexKey &k = idxNew.keys[idxNew.nkeys];
            memset(&k, 0, sizeof(k));
            strcpy(k.name, re.name);
            k.size = re.size;
            k.stamp = re.stamp;
            k.dir = re.dir ? 1 : 0;
            k.first = (uint16_t)idxNew.nrecs;
            idxCur = idxNew.nkeys++;
        }
        const int old = oldOf ? oldOf[i] : -1;
        // as it was: its games from the index (a folder that gave none looked
        // into, and a file that gave none when entries were added or gone)
        if (old >= 0 && (idxOld.keys[old].count || (!re.dir && !entriesMoved)))
        {
            scanReplay = true;
            replayed++;
            for (int r = 0; r < idxOld.keys[old].count && ngames < MAX_GAMES; r++)
            {
                games[ngames] = idxOld.recs[idxOld.keys[old].first + r];
                games[ngames].fromIndex = true;
                addGame();
            }
            scanReplay = false;
            continue;
        }
        strcpy(fno->fname, re.name);
        fno->fsize = re.size;
        fno->fdate = (WORD)(re.stamp >> 16);
        fno->ftime = (WORD)re.stamp;
        fno->fattrib = re.dir ? AM_DIR : 0;
        const int before = idxNew.nrecs;
        probeEntry(fno);
        probed++;
        if (old < 0 || idxNew.nrecs != before)
            changed = true;
    }
    idxCur = -1;
    if (shown)
        drawScanScreen(rootCount, rootCount, false);
    Frens::f_free(oldOf);
    const uint64_t t4 = Frens::time_us();
    bool written = false;
    if (changed && idxNew.keys && !idxFull)
        written = indexWrite(ident);
    else if (changed && hadIndex)
        f_unlink(INDEX_FILE); // (its games no longer all there)
    indexFree(idxOld);
    indexFree(idxNew);
    Frens::f_free(rootList);
    rootList = nullptr;
    const int entries = rootCount;
    rootCount = 0;
    Frens::f_free(romsetsList);
    romsetsList = nullptr;
    romsetsTried = false;
    Frens::f_free(fno);
    Frens::f_free(d);
    // by title, A to Z: the order sorted, then the games moved once
    {
        uint16_t *order = (uint16_t *)Frens::f_malloc(sizeof(uint16_t) * (ngames ? ngames : 1));
        Game *moved = order ? (Game *)Frens::f_malloc(sizeof(Game) * (ngames ? ngames : 1)) : nullptr;
        if (moved)
        {
            for (int i = 0; i < ngames; i++)
                order[i] = (uint16_t)i;
            for (int i = 1; i < ngames; i++)
                for (int j = i; j > 0 && strcasecmp(gameTitle(order[j - 1]), gameTitle(order[j])) > 0; j--)
                {
                    const uint16_t t = order[j];
                    order[j] = order[j - 1];
                    order[j - 1] = t;
                }
            for (int i = 0; i < ngames; i++)
                moved[i] = games[order[i]];
            memcpy(games, moved, sizeof(Game) * ngames);
        }
        else
        {
            Game &t = games[MAX_GAMES];
            for (int i = 1; i < ngames; i++)
                for (int j = i; j > 0 && strcasecmp(gameTitle(j - 1), gameTitle(j)) > 0; j--)
                {
                    t = games[j];
                    games[j] = games[j - 1];
                    games[j - 1] = t;
                }
        }
        Frens::f_free(moved);
        Frens::f_free(order);
    }
    // two games of one title whose lines read alike (one game in two sets:
    // xenocris and xenocrisis): the year and the set's name under each
    for (int i = 1; i < ngames; i++)
        if (strcasecmp(gameTitle(i - 1), gameTitle(i)) == 0 && strcmp(games[i - 1].sub, games[i].sub) == 0)
            for (int k = i - 1; k <= i; k++)
            {
                Game &g = games[k];
                const bool year = isdigit((unsigned char)g.sub[0]) && isdigit((unsigned char)g.sub[3]) &&
                                  (g.sub[4] == ' ' || g.sub[4] == 0);
                char y[5] = "";
                if (year)
                    memcpy(y, g.sub, 4);
                snprintf(g.sub, sizeof(g.sub), "%s%s%s", y, year ? " " : "", g.folder);
            }
    const uint64_t t5 = Frens::time_us();
    // a hash of the list as it is shown and started (the same from the index
    // as from looking into each entry)
    uint32_t lh = 2166136261u;
    auto mix = [&](const void *v, size_t n) {
        for (size_t b = 0; b < n; b++)
            lh = (lh ^ ((const uint8_t *)v)[b]) * 16777619u;
    };
    for (int i = 0; i < ngames; i++)
    {
        const Game &g = games[i];
        mix(&g.id, sizeof(g.id));
        mix(g.folder, strlen(g.folder));
        mix(g.size, sizeof(g.size));
        mix(g.stamp, sizeof(g.stamp));
        mix(&g.ngoOnly, 1);
        mix(g.title, strlen(g.title));
        mix(g.sub, strlen(g.sub));
        mix(g.neo, strlen(g.neo));
        mix(&g.src, 1);
        mix(&g.vbSplit, sizeof(g.vbSplit));
        mix(&g.p1Ofs, sizeof(g.p1Ofs));
        mix(g.neoOfs, sizeof(g.neoOfs));
    }
    // the list when it is new (over the serial port each line takes some
    // milliseconds)
    static const char *const srcName[] = {"Darksoft", "MAME folder", ".neo", "zip"};
    if (changed)
        for (int i = 0; i < ngames; i++)
            printf("%-10s %-40s %6lu KB  %s\n", gameSet(i), gameTitle(i), (unsigned long)(gameBytes(i) / 1024),
                   games[i].ngoOnly ? "copy only" : srcName[games[i].src]);
    printf("%d games in %lu ms: the folder's list (%d entries) %lu ms, the firmware's hash %lu ms, %d from the "
           "index%s, %d looked into %lu ms (%lu zips: %lu ms)%s; list %08lx\n",
           ngames, (unsigned long)((t5 - t0) / 1000), entries, (unsigned long)((t1 - t0) / 1000),
           (unsigned long)((t2 - t1) / 1000), replayed, hadIndex ? "" : " (none)", probed,
           (unsigned long)((t4 - t3) / 1000), (unsigned long)zipsProbed, (unsigned long)(zipProbeUs / 1000),
           written ? ", index written" : changed ? ", index NOT written" : "", (unsigned long)lh);
}

// A game listed from the index, as it is started: its entry looked into
// again. What it gives now replaces the index's (made anew at the next
// scan); nullptr, or why it cannot start.
static const char *recheckGame(int g)
{
    if (!games[g].fromIndex)
        return nullptr;
    const uint64_t t0 = Frens::time_us();
    games[g].fromIndex = false;
    char path[sizeof(Game::neo) + 16];
    snprintf(path, sizeof(path), ROMROOT "/%s", games[g].neo[0] ? games[g].neo : games[g].folder);
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    recheckFound = recheckChanged = false;
    if (fno && f_stat(path, fno) == FR_OK && ngames <= MAX_GAMES)
    {
        recheckFor = g;
        scanReplay = true; // (no "there already")
        probeEntry(fno);
        scanReplay = false;
        recheckFor = -1;
    }
    Frens::f_free(fno);
    printf("%s: %s (%lu ms)\n", path,
           !recheckFound ? "the game is not there any more" : recheckChanged ? "changed since the scan" : "as listed",
           (unsigned long)((Frens::time_us() - t0) / 1000));
    if (!recheckFound || recheckChanged)
        f_unlink(INDEX_FILE);
    return recheckFound ? nullptr : "Its files are not on the card any more.";
}

// ---------------------------------------------------------------------------
// Memory: SRAM's heap (what the drivers allocate: the I2S ring, USB) and
// PSRAM, where Frens::f_malloc() allocates on these boards.
// ---------------------------------------------------------------------------
extern "C" char __StackLimit;

// SRAM the heap can still give: above its top, and freed inside it
static uint32_t sramHeapFree()
{
    const struct mallinfo mi = mallinfo();
    return (uint32_t)(&__StackLimit - (char *)sbrk(0)) + (uint32_t)mi.fordblks;
}

// NULL when it does not fit (Frens::f_malloc() panics then): a game too
// large for PSRAM has regions put into flash instead (startGame()).
static void *psramAlloc(uint32_t size)
{
    if (!Frens::isPsramEnabled() || !size)
        return nullptr;
    return PicoPlusPsram::getInstance().Malloc(size);
}

static void psramFree(void *p)
{
    if (p)
        Frens::f_free(p);
}

// The Z80's hot pages (ng_set_z80_hot()): from SRAM's heap, which nothing
// else takes from once a game runs (FatFs's name buffer is static,
// Frens::f_malloc() takes PSRAM, the USB's pools are static) but newlib's
// small blocks; SRAM_HEAP_KEEP of it is left for those. As many as fit, up
// to 40 (Metal Slug 2's play: 66% of the Z80's instructions in 16 pages, 92%
// in 32, 98% in 40).
#define Z80_HOT_SLOTS 40
#ifdef NG_SRAM_HEAP_KEEP
#define SRAM_HEAP_KEEP NG_SRAM_HEAP_KEEP // (a measuring build's, whose code takes more SRAM)
#else
#define SRAM_HEAP_KEEP (4 * 1024)
#endif
static void *z80HotMem = nullptr;

// The sprites' rows fetched ahead (ng_set_sprite_fetch()): from the same
// heap, before the Z80's hot pages (it saves more). After ng_start(): the
// Z80's pages of the game before are not used any more.
static void *spriteFetchMem = nullptr;

// What malloc() can still give: the heap taken into newlib's free list
// first (Frens::claimHeap()), as newlib grows it only in 4 KB steps (the
// heap's top would count up to 4 KB it cannot give; and malloc() panics).
static uint32_t sramHeapUsable()
{
    Frens::claimHeap();
    // The whole pages left above the heap, which claimHeap() can leave (it
    // claims more than one): newlib grows the heap only for a block larger
    // than its top's free space, and then by the whole block, so the top is
    // taken first and the block made the pages' size.
    const size_t pages = (size_t)(&__StackLimit - (char *)sbrk(0)) & ~(size_t)4095;
    if (pages >= 4096)
    {
        const size_t top = (size_t)mallinfo().keepcost;
        void *volatile fill = top > 64 ? malloc(top - 32) : nullptr;
        void *volatile block = malloc(pages - 256);
        free(block);
        free(fill);
    }
    return (uint32_t)mallinfo().fordblks;
}

static void startSpriteFetch()
{
    ng_set_sprite_fetch(nullptr, 0);
    free(spriteFetchMem);
    spriteFetchMem = nullptr;
    free(z80HotMem);
    z80HotMem = nullptr;
    // as much of its log as there is room for
    const uint32_t room = sramHeapUsable();
#if NG_FRAME_STATS
    {
        const struct mallinfo mi = mallinfo();
        printf("  heap: arena %lu, in use %lu, free %lu, top %lu, above it %lu\n", (unsigned long)mi.arena,
               (unsigned long)mi.uordblks, (unsigned long)mi.fordblks, (unsigned long)mi.keepcost,
               (unsigned long)(&__StackLimit - (char *)sbrk(0)));
    }
#endif
    uint32_t n = ng_sprite_fetch_bytes();
    if (n + SRAM_HEAP_KEEP > room)
        n = room > SRAM_HEAP_KEEP ? (room - SRAM_HEAP_KEEP) & ~7u : 0;
    if (n >= ng_sprite_fetch_min_bytes())
        spriteFetchMem = malloc(n);
    if (!ng_set_sprite_fetch(spriteFetchMem, n))
    {
        free(spriteFetchMem);
        spriteFetchMem = nullptr;
    }
    printf("Sprite rows fetched ahead: %s (%lu bytes of SRAM, at most %lu; heap room %lu)\n",
           spriteFetchMem ? "yes" : "no", (unsigned long)(spriteFetchMem ? n : 0),
           (unsigned long)ng_sprite_fetch_bytes(), (unsigned long)room);
}

static void startZ80Hot()
{
    free(z80HotMem);
    z80HotMem = nullptr;
    int slots = Z80_HOT_SLOTS;
    const uint32_t room = sramHeapUsable();
    while (slots > 0 && ng_z80_hot_bytes(slots) + SRAM_HEAP_KEEP > room)
        slots--;
    if (slots > 0)
        z80HotMem = malloc(ng_z80_hot_bytes(slots));
    slots = ng_set_z80_hot(z80HotMem, z80HotMem ? slots : 0);
    printf("Z80 hot pages: %d (%lu bytes of SRAM)\n", slots, (unsigned long)(slots ? ng_z80_hot_bytes(slots) : 0));
}

// ---------------------------------------------------------------------------
// The BIOS: the UniBIOS, 128 KB, as uni-bios.rom or inside its zip (the
// release's uni-bios-40.zip), in BIOSDIR - the folder the other emulators
// keep their BIOSes in - or else in ROMROOT. Kept in PSRAM.
// ---------------------------------------------------------------------------
#define BIOS_SIZE 0x20000u
static uint8_t *bios = nullptr;
static char biosFrom[80]; // its path

static bool readFileAt(FIL *f, uint32_t ofs, void *buf, uint32_t n)
{
    UINT br = 0;
    return f_lseek(f, ofs) == FR_OK && f_read(f, buf, n, &br) == FR_OK && br == n;
}

static inline uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static inline uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// A file of a zip, stored or deflated, checked against its CRC: `member`
// (any case), or without one the first *.rom; `size` bytes, of which the
// first `keep` go to out.
static bool zipRead(FIL *f, const char *member, uint8_t *out, uint32_t keep, uint32_t size)
{
    const uint32_t zipSize = (uint32_t)f_size(f);
    if (zipSize < 22)
        return false;
    // the end of the central directory, after which a comment of up to 1 KB
    // (MAME's sets carry TorrentZip's, 22 bytes)
    const uint32_t tail = zipSize < 22 + 1024 ? zipSize : 22 + 1024;
    uint8_t *end = (uint8_t *)Frens::f_malloc(tail);
    uint8_t eocd[22];
    bool found = false;
    if (end && readFileAt(f, zipSize - tail, end, tail))
        for (int i = (int)tail - 22; i >= 0 && !found; i--)
            if (le32(end + i) == 0x06054b50 && (uint32_t)i + 22 + le16(end + i + 20) == tail)
            {
                memcpy(eocd, end + i, 22);
                found = true;
            }
    Frens::f_free(end);
    if (!found)
        return false;
    const uint32_t cdSize = le32(eocd + 12), cdOfs = le32(eocd + 16);
    if (cdSize > 65536 || cdOfs + cdSize > zipSize)
        return false;
    uint8_t *cd = (uint8_t *)Frens::f_malloc(cdSize);
    if (!cd || !readFileAt(f, cdOfs, cd, cdSize))
    {
        Frens::f_free(cd);
        return false;
    }
    bool ok = false;
    for (uint32_t p = 0; p + 46 <= cdSize && le32(cd + p) == 0x02014b50 && !ok;)
    {
        const uint8_t *e = cd + p;
        const uint16_t method = le16(e + 10), nameLen = le16(e + 28);
        const uint32_t crc = le32(e + 16), comp = le32(e + 20), plain = le32(e + 24), lho = le32(e + 42);
        char name[64];
        const int n = nameLen < sizeof(name) - 1 ? nameLen : sizeof(name) - 1;
        memcpy(name, e + 46, (size_t)n);
        name[n] = 0;
        p += 46u + nameLen + le16(e + 30) + le16(e + 32);
        const int len = (int)strlen(name);
        const bool wanted = member ? strcasecmp(name, member) == 0 : len >= 4 && strcasecmp(name + len - 4, ".rom") == 0;
        if (plain != size || !wanted || (method != 0 && method != 8))
            continue;
        uint8_t lh[30];
        if (!readFileAt(f, lho, lh, 30) || le32(lh) != 0x04034b50)
            continue;
        const uint32_t data = lho + 30u + le16(lh + 26) + le16(lh + 28);
        // the whole file, for its CRC: into out, or a buffer when only a part is kept
        uint8_t *whole = keep == size ? out : (uint8_t *)Frens::f_malloc(size);
        if (!whole)
            break;
        if (method == 0)
            ok = comp == size && readFileAt(f, data, whole, size);
        else
        {
            uint8_t *in = (uint8_t *)Frens::f_malloc(comp);
            // the inflate state (11 KB) is not for the 4 KB stack
            tinfl_decompressor *inf = (tinfl_decompressor *)Frens::f_malloc(sizeof(tinfl_decompressor));
            if (in && inf && readFileAt(f, data, in, comp))
            {
                tinfl_init(inf);
                size_t inBytes = comp, outBytes = size;
                const tinfl_status st = tinfl_decompress(inf, in, &inBytes, whole, whole, &outBytes,
                                                         TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
                ok = st == TINFL_STATUS_DONE && outBytes == size;
            }
            Frens::f_free(inf);
            Frens::f_free(in);
        }
        if (ok && (uint32_t)mz_crc32(MZ_CRC32_INIT, whole, size) != crc)
            ok = false;
        if (whole != out)
        {
            if (ok)
                memcpy(out, whole, keep);
            Frens::f_free(whole);
        }
    }
    Frens::f_free(cd);
    return ok;
}

// The 128 KB *.rom of a zip whose name holds "bios" (the UniBIOS's)
static bool biosFromZip(FIL *f, uint8_t *out)
{
    return zipRead(f, nullptr, out, BIOS_SIZE, BIOS_SIZE);
}

// A file of the MVS's system board (sfix.sfix, sm1.sm1): `size` bytes, of
// which the first `keep` go to out, from the first place that has it - a
// loose file in BIOSDIR, MAME's neogeo.zip there, a loose file in ROMROOT,
// neogeo.zip there; `from` its path
#define MVS_ZIP "neogeo.zip"
static bool mvsFile(const char *name, uint8_t *out, uint32_t keep, uint32_t size, char *from, size_t fromLen)
{
    static const char *const dirs[] = {BIOSDIR, ROMROOT};
    FIL *f = (FIL *)Frens::f_malloc(sizeof(FIL));
    bool ok = false;
    for (int d = 0; f && d < 2 && !ok; d++)
    {
        snprintf(from, fromLen, "%s/%s", dirs[d], name);
        if (f_open(f, from, FA_READ) == FR_OK)
        {
            ok = f_size(f) == size && readFileAt(f, 0, out, keep);
            f_close(f);
            if (ok)
                break;
        }
        snprintf(from, fromLen, "%s/" MVS_ZIP, dirs[d]);
        if (f_open(f, from, FA_READ) == FR_OK)
        {
            ok = zipRead(f, name, out, keep, size);
            f_close(f);
        }
    }
    Frens::f_free(f);
    if (!ok)
        snprintf(from, fromLen, "MISSING");
    return ok;
}

// `word` in a name, in any case
static bool hasWord(const char *name, const char *word)
{
    const size_t n = strlen(word);
    for (const char *p = name; strlen(p) >= n; p++)
        if (strncasecmp(p, word, n) == 0)
            return true;
    return false;
}

// The UniBIOS from `dir`: uni-bios.rom, or a zip holding it - in BIOSDIR,
// which other systems' BIOSes share, one with "uni" and "bios" in its name,
// in ROMROOT any with "bios"
static bool uniBiosFrom(const char *dir, bool shared, FIL *f, DIR *d, FILINFO *fno)
{
    char path[80];
    snprintf(path, sizeof(path), "%s/uni-bios.rom", dir);
    bool ok = false;
    if (f_open(f, path, FA_READ) == FR_OK)
    {
        ok = f_size(f) == BIOS_SIZE && readFileAt(f, 0, bios, BIOS_SIZE);
        f_close(f);
        if (ok)
            snprintf(biosFrom, sizeof(biosFrom), "%s", path);
    }
    if (ok || f_opendir(d, dir) != FR_OK)
        return ok;
    while (!ok && f_readdir(d, fno) == FR_OK && fno->fname[0])
    {
        const int len = (int)strlen(fno->fname);
        if ((fno->fattrib & AM_DIR) || len < 4 || strcasecmp(fno->fname + len - 4, ".zip") != 0 ||
            !hasWord(fno->fname, "bios") || (shared && !hasWord(fno->fname, "uni")))
            continue;
        snprintf(path, sizeof(path), "%s/%s", dir, fno->fname);
        if (f_open(f, path, FA_READ) == FR_OK)
        {
            ok = biosFromZip(f, bios);
            f_close(f);
            if (ok)
                snprintf(biosFrom, sizeof(biosFrom), "%s", path);
        }
    }
    f_closedir(d);
    return ok;
}

static bool loadUniBios()
{
    if (!bios && !(bios = (uint8_t *)psramAlloc(BIOS_SIZE)))
        return false;
    FIL *f = (FIL *)Frens::f_malloc(sizeof(FIL));
    DIR *d = (DIR *)Frens::f_malloc(sizeof(DIR));
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    const bool ok = f && d && fno && (uniBiosFrom(BIOSDIR, true, f, d, fno) || uniBiosFrom(ROMROOT, false, f, d, fno));
    Frens::f_free(fno);
    Frens::f_free(d);
    Frens::f_free(f);
    if (ok)
        printf("BIOS: %s\n", biosFrom);
    else
        printf("BIOS: no uni-bios.rom (or its zip) in " BIOSDIR " or " ROMROOT "\n");
    return ok;
}

// ---------------------------------------------------------------------------
// Screens
// ---------------------------------------------------------------------------
static void drawNoGamesScreen()
{
    int row = 1;
    screenClear(SCR_BG);
    screenText(-1, row++, "picoNeoGeo", SCR_HI, SCR_BG);
    row++;
    if (!Frens::isPsramEnabled())
    {
        screenText(1, row++, "This board has no PSRAM.", SCR_HI, SCR_BG);
        row++;
        screenText(1, row++, "The games need a board with", SCR_FG, SCR_BG);
        screenText(1, row++, "PSRAM, such as the Adafruit Fruit", SCR_FG, SCR_BG);
        screenText(1, row++, "Jam or the Pimoroni Pico Plus 2.", SCR_FG, SCR_BG);
    }
    else if (!sdOk)
    {
        screenText(1, row++, "No SD card found.", SCR_HI, SCR_BG);
    }
    else if (!biosOk)
    {
        screenText(1, row++, "No BIOS found.", SCR_HI, SCR_BG);
        row++;
        screenText(1, row++, "Copy the UniBIOS, uni-bios.rom or", SCR_FG, SCR_BG);
        screenText(1, row++, "its zip as released, to", SCR_FG, SCR_BG);
        screenText(3, row++, BIOSDIR, SCR_FILE, SCR_BG);
    }
    else
    {
        screenText(1, row++, "No game found.", SCR_HI, SCR_BG);
        row++;
        screenText(1, row++, "Copy each game's Darksoft folder", SCR_FG, SCR_BG);
        screenText(1, row++, "(prom, crom0, srom, m1rom, vroma0)", SCR_FG, SCR_BG);
        screenText(1, row++, "to " ROMROOT ", named after its", SCR_FG, SCR_BG);
        screenText(1, row++, "MAME set, such as", SCR_FG, SCR_BG);
        screenText(3, row++, ROMROOT "/mslug", SCR_FILE, SCR_BG);
        row++;
        screenText(1, row++, "or its NeoSD .neo file, such as", SCR_FG, SCR_BG);
        screenText(3, row++, ROMROOT "/Metal Slug (mslug).neo", SCR_FILE, SCR_BG);
        row++;
        screenText(1, row++, "or its MAME zip, such as", SCR_FG, SCR_BG);
        screenText(3, row++, ROMROOT "/mslug.zip", SCR_FILE, SCR_BG);
    }
    screenText(1, 26, "SELECT+START opens settings, which", SCR_HI, SCR_BG);
    screenText(1, 27, "can enter USB drive mode.", SCR_HI, SCR_BG);
}

// A game whose files looked complete could not be started.
static void drawFailedScreen(int g, const char *why)
{
    screenClear(SCR_BG);
    screenText(1, 2, gameTitle(g), SCR_HI, SCR_BG);
    screenText(1, 4, "could not be started:", SCR_FG, SCR_BG);
    screenText(1, 6, why, SCR_FILE, SCR_BG);
    screenText(1, 27, "Press START to continue.", SCR_HI, SCR_BG);
}

// The screen while a game loads from the SD card (a few seconds): its title
// and a bar.
#define LOAD_BAR_X0 60
#define LOAD_BAR_X1 260
#define LOAD_BAR_Y0 124
#define LOAD_BAR_Y1 134

static void drawLoadBar(uint32_t done, uint32_t total)
{
    const int inner = LOAD_BAR_X1 - LOAD_BAR_X0 - 4;
    const int fill = LOAD_BAR_X0 + 2 + (total ? (int)((uint64_t)inner * (done < total ? done : total) / total) : 0);
    for (int y = LOAD_BAR_Y0; y < LOAD_BAR_Y1; y++)
    {
        uint16_t *d = fbLine(y);
        for (int x = LOAD_BAR_X0; x < LOAD_BAR_X1; x++)
        {
            const bool edge = y == LOAD_BAR_Y0 || y == LOAD_BAR_Y1 - 1 || x == LOAD_BAR_X0 || x == LOAD_BAR_X1 - 1;
            const bool gap = y == LOAD_BAR_Y0 + 1 || y == LOAD_BAR_Y1 - 2 || x == LOAD_BAR_X0 + 1 || x == LOAD_BAR_X1 - 2;
            d[x] = edge ? SCR_FG : (!gap && x < fill) ? SCR_HI : SCR_BG;
        }
    }
}

static void drawLoadingScreen(int g)
{
    screenClear(SCR_BG);
    screenText(-1, 11, gameTitle(g), SCR_FILE, SCR_BG);
    drawLoadBar(0, 1);
    screenText(-1, 18, "Loading...", SCR_FG, SCR_BG);
}

// ---------------------------------------------------------------------------
// The game chosen last: LASTSET.TXT holds its set's name.
// ---------------------------------------------------------------------------
#ifdef NG_FORCE_DISC
// A build for timing on the board (CMake NG_FORCE_DISC "a|b|=set"): the
// first Neo Geo CD disc whose title holds a, then (with NG_AUTOPLAY, each
// after its NG_TOUR_FRAMES) b's, then the cartridge set's, NG_TOUR_CART_FRAMES.
// The place in the list is kept in watchdog scratch 2 across a restart after
// a copy into flash.
#ifndef NG_TOUR_FRAMES
#define NG_TOUR_FRAMES 13500
#endif
#ifndef NG_TOUR_CART_FRAMES
#define NG_TOUR_CART_FRAMES 7200
#endif
#define TOUR_MARK 0x54000000u
static int tourAt = 0;

// the game of the list's k-th entry, or -1
static int tourGame(int k)
{
    const char *p = NG_FORCE_DISC;
    for (int i = 0; i < k && p; i++)
        if ((p = strchr(p, '|')) != nullptr)
            p++;
    if (!p || !*p)
        return -1;
    char w[40];
    snprintf(w, sizeof(w), "%.*s", (int)strcspn(p, "|"), p);
    for (int g = 0; g < ngames; g++)
        if (w[0] == '=' ? !games[g].cd && strcasecmp(gameSet(g), w + 1) == 0
                        : games[g].cd && hasWord(gameTitle(g), w))
            return g;
    return -2;
}
#endif

static int readLastGame()
{
#ifdef NG_FORCE_DISC
    {
        const int g = tourGame(tourAt);
        if (g >= 0)
            return g;
    }
#endif
#ifdef NG_FORCE_SET
    // a build for timing on the board (CMake NG_FORCE_SET): this game,
    // whatever was played last
    for (int g = 0; g < ngames; g++)
        if (strcasecmp(NG_FORCE_SET, gameSet(g)) == 0)
            return g;
#endif
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    int game = 0;
    char name[16] = {};
    UINT br = 0;
    if (fil && f_open(fil, LASTSET_FILE, FA_READ) == FR_OK)
    {
        if (f_read(fil, name, sizeof(name) - 1, &br) == FR_OK)
        {
            name[br] = 0;
            for (int g = 0; g < ngames; g++)
                if (strcasecmp(name, gameSet(g)) == 0)
                    game = g;
        }
        f_close(fil);
    }
    Frens::f_free(fil);
    return game;
}

static void writeLastGame(int g)
{
    if (!sdOk || readLastGame() == g)
        return;
    f_mkdir(GAMESAVEDIR);
    f_mkdir(SAVEDIR);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    const char *name = gameSet(g);
    UINT bw = 0;
    if (fil && f_open(fil, LASTSET_FILE, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
    {
        f_write(fil, name, (UINT)strlen(name), &bw);
        f_close(fil);
    }
    Frens::f_free(fil);
}

// A Neo Geo CD disc's machine (its section below): the saves and the
// UniBIOS's settings read its backup RAM
static ng_cd_t cdm;                // its RAM (PSRAM) while a disc runs
static volatile bool cdOn = false; // a disc runs: core1 mixes its CD audio
static bool uniBramRead(int *region, bool *arcade);
static void bramSave();

// ---------------------------------------------------------------------------
// The AES memory card: one per game, /SAVES/NEOGEO/<SET>.MC, 2 KB as MAME
// keeps them (SNK's NEO-IC8); a new one formatted (ng_memcard_format()), so
// the game can save to it at once. It is in the slot whenever a game runs. Saved once the game has changed it and
// then left it alone for a second (the BIOS writes a save over a few
// frames), and when the settings menu opens; the card's reader for the
// samples and the graphics gives the card back for that (sdstream_run()).
// ---------------------------------------------------------------------------
#define MEMCARD_QUIET_FRAMES 60
static bool uniFollow(bool write); // (the UniBIOS's settings, below)
static bool uniChanged();
static uint8_t *memcard;      // NG_MEMCARD_BYTES, PSRAM
static int memcardGame = -1;  // the game whose card it holds
static bool memcardDirty;     // changed since it was saved
static int memcardQuiet;      // frames since the game last changed it

static void memcardPath(int g, char *path, size_t n)
{
    snprintf(path, n, SAVEDIR "/%s.MC", gameSet(g));
}

static void memcardSave()
{
    if (memcardGame >= 0 && ng_memcard_written()) // (a disc's backup RAM is told the same way: bramSave())
        memcardDirty = true;
    if (!memcardDirty || memcardGame < 0 || !sdOk)
        return;
    memcardDirty = false; // a card that cannot be written: not tried every frame
    const uint64_t t0 = Frens::time_us();
    if (sdstream_active())
        sdstream_run(0); // the card FatFs's; the game's next frame gives it back
    f_mkdir(GAMESAVEDIR);
    f_mkdir(SAVEDIR);
    char path[48];
    memcardPath(memcardGame, path, sizeof(path));
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    UINT bw = 0;
    bool ok = fil && f_open(fil, path, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK;
    if (ok)
    {
        ok = f_write(fil, memcard, NG_MEMCARD_BYTES, &bw) == FR_OK && bw == NG_MEMCARD_BYTES;
        ok = f_close(fil) == FR_OK && ok;
    }
    Frens::f_free(fil);
    printf("Memory card %s %s (%lu ms)\n", ok ? "saved to" : "NOT saved to", path,
           (unsigned long)((Frens::time_us() - t0) / 1000));
    uniFollow(true);
}

// a frame of the game's: the card saved a second after its last change
static void memcardTick()
{
    if (ng_memcard_written())
    {
        memcardDirty = true;
        memcardQuiet = 0;
    }
    else if (memcardDirty && ++memcardQuiet >= MEMCARD_QUIET_FRAMES)
        memcardSave();
}

// g's card into the slot (the card the slot held saved first)
static void memcardLoad(int g)
{
    memcardSave();
    memcardGame = -1;
    memcardDirty = false;
    memcardQuiet = 0;
    ng_set_memcard(nullptr);
    if (!memcard)
        return;
    char path[48];
    memcardPath(g, path, sizeof(path));
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    UINT br = 0;
    if (fil && f_open(fil, path, FA_READ) == FR_OK)
    {
        if (f_size(fil) == NG_MEMCARD_BYTES && f_read(fil, memcard, NG_MEMCARD_BYTES, &br) == FR_OK &&
            br == NG_MEMCARD_BYTES)
            printf("  memory card: %s\n", path);
        else
        {
            printf("  memory card: %s is not a 2 KB card; a new one instead\n", path);
            ng_memcard_format(memcard);
        }
        f_close(fil);
    }
    else
    {
        ng_memcard_format(memcard);
        printf("  memory card: new (%s from its first save)\n", path);
    }
    Frens::f_free(fil);
    memcardGame = g;
    ng_set_memcard(memcard);
}

// ---------------------------------------------------------------------------
// The MVS's backup RAM: one per game, /SAVES/NEOGEO/<SET>.SRM, 64 KB, the
// bytes of MAME's saveram file. The BIOS counts the frames and the play time
// in its first 256 bytes every frame; past them the games keep their high
// scores and the BIOS the soft DIP switches. Saved a second after a change
// there (ng_backup_written(): NG_BACKUP_GAME), and with the rest when the
// settings menu opens, as the memory card is. A save writes only the 512-byte
// sectors changed since the last one (ng_backup_sectors()) into the file, a
// few milliseconds instead of the 70 of all 64 KB, which held up the game's
// frames and its sound; the whole file when it is new.
// ---------------------------------------------------------------------------
static uint16_t *backupRam;  // NG_BACKUP_WORDS, PSRAM, while the MVS is loaded
static int backupGame = -1;  // the game whose backup RAM it holds
static bool backupDirty;     // changed since it was saved
static bool backupWanted;    // a change past the BIOS's bytes: saved once it is quiet
static int backupQuiet;      // frames since that change
static uint32_t backupSectors[NG_BACKUP_SECTORS / 32]; // changed since it was saved
static bool backupOnCard;    // the file holds all of it but backupSectors
static int mvsClock[7];      // the calendar's time: year, month, day, weekday, hour, minute, second
static void writeConfig();

static void backupPath(int g, char *path, size_t n)
{
    snprintf(path, n, SAVEDIR "/%s.SRM", gameSet(g));
}

static void backupSave()
{
    if (backupGame < 0 || !backupRam)
        return;
    if (ng_backup_written())
        backupDirty = true;
    if (!backupDirty || !sdOk)
        return;
    backupDirty = backupWanted = false; // a file that cannot be written: not tried every frame
    const uint64_t t0 = Frens::time_us();
    if (sdstream_active())
        sdstream_run(0); // the card FatFs's; the game's next frame gives it back
    f_mkdir(GAMESAVEDIR);
    f_mkdir(SAVEDIR);
    char path[48];
    backupPath(backupGame, path, sizeof(path));
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    UINT bw = 0;
    const UINT n = NG_BACKUP_WORDS * sizeof(uint16_t);
    const uint8_t *bytes = (const uint8_t *)backupRam;
    ng_backup_sectors(backupSectors);
    unsigned sectors = 0;
    bool ok = false;
    // the changed sectors, a run of them a write, into the file as it is
    if (fil && backupOnCard && f_open(fil, path, FA_WRITE | FA_OPEN_EXISTING) == FR_OK)
    {
        ok = f_size(fil) == n;
        for (unsigned s = 0; ok && s < NG_BACKUP_SECTORS;)
        {
            if (!(backupSectors[s / 32] & (1u << (s % 32))))
            {
                s++;
                continue;
            }
            unsigned e = s + 1;
            while (e < NG_BACKUP_SECTORS && (backupSectors[e / 32] & (1u << (e % 32))))
                e++;
            const UINT len = (e - s) * 512;
            ok = f_lseek(fil, (FSIZE_t)s * 512) == FR_OK && f_write(fil, bytes + s * 512, len, &bw) == FR_OK &&
                 bw == len;
            sectors += e - s;
            s = e;
        }
        ok = f_close(fil) == FR_OK && ok;
    }
    // else all of it, in a new file
    if (fil && !ok && f_open(fil, path, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
    {
        ok = f_write(fil, backupRam, n, &bw) == FR_OK && bw == n;
        ok = f_close(fil) == FR_OK && ok;
        sectors = NG_BACKUP_SECTORS;
    }
    Frens::f_free(fil);
    backupOnCard = ok;
    if (ok)
        memset(backupSectors, 0, sizeof(backupSectors));
#ifdef NG_BACKUP_VERIFY
    const uint64_t t1 = Frens::time_us();
#endif
    // the calendar's time with it: it goes on from there the next time (and
    // the UniBIOS's settings, changed in its menu)
    ng_rtc_get_time(&mvsClock[0], &mvsClock[1], &mvsClock[2], &mvsClock[3], &mvsClock[4], &mvsClock[5], &mvsClock[6]);
    uniFollow(false);
    writeConfig();
#ifdef NG_BACKUP_VERIFY
    // (a test build's) the file read back and compared, outside the time shown
    const uint64_t tv = Frens::time_us();
    unsigned bad = 0;
    if (ok)
    {
        FIL *vf = (FIL *)Frens::f_malloc(sizeof(FIL));
        uint8_t *buf = (uint8_t *)Frens::f_malloc(512);
        UINT br = 0;
        if (vf && buf && f_open(vf, path, FA_READ) == FR_OK)
        {
            for (unsigned s = 0; s < NG_BACKUP_SECTORS; s++)
                if (f_read(vf, buf, 512, &br) != FR_OK || br != 512 || memcmp(buf, bytes + s * 512, 512))
                    bad++;
            f_close(vf);
        }
        else
            bad = NG_BACKUP_SECTORS;
        Frens::f_free(buf);
        Frens::f_free(vf);
    }
    printf("Backup RAM check: %u sectors differ from the file\n", bad);
    const uint64_t verify = Frens::time_us() - tv;
    (void)t1;
#else
    const uint64_t verify = 0;
#endif
    printf("Backup RAM %s %s (%u sectors, %lu ms)\n", ok ? "saved to" : "NOT saved to", path, sectors,
           (unsigned long)((Frens::time_us() - t0 - verify) / 1000));
}

// a frame of the game's
static void backupTick()
{
    if (backupGame < 0)
        return;
    const int w = ng_backup_written();
    if (w)
        backupDirty = true;
    if (w & NG_BACKUP_GAME)
    {
        backupWanted = true;
        backupQuiet = 0;
    }
    else if (!backupWanted && uniChanged()) // (in the BIOS's first 256 bytes)
        backupWanted = true;
    else if (backupWanted && ++backupQuiet >= MEMCARD_QUIET_FRAMES)
        backupSave();
}

// g's backup RAM, after ng_start() (the one held before saved first); none
// on the AES
static void backupLoad(int g)
{
    backupSave();
    backupGame = -1;
    backupDirty = backupWanted = false;
    backupQuiet = 0;
    backupOnCard = false;
    memset(backupSectors, 0, sizeof(backupSectors));
    if (!mvsLoaded || !backupRam)
        return;
    char path[48];
    backupPath(g, path, sizeof(path));
    const UINT n = NG_BACKUP_WORDS * sizeof(uint16_t);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    UINT br = 0;
    bool ok = false;
    if (fil && f_open(fil, path, FA_READ) == FR_OK)
    {
        ok = f_size(fil) == n && f_read(fil, backupRam, n, &br) == FR_OK && br == n;
        f_close(fil);
        printf("  backup RAM: %s%s\n", path, ok ? "" : " is not 64 KB; cleared instead");
    }
    else
        printf("  backup RAM: new (%s from its first save)\n", path);
    Frens::f_free(fil);
    if (!ok)
        memset(backupRam, 0, n);
    backupOnCard = ok; // (else the first save writes all of it)
    (void)ng_backup_written(); // nothing to save yet
    uint32_t none[NG_BACKUP_SECTORS / 32] = {};
    ng_backup_sectors(none);
    backupGame = g;
}

// ---------------------------------------------------------------------------
// The system, with the UniBIOS: its region and mode (console or arcade) are
// rows of the settings menu (menuSetEmulatorOptions), for all games. Arcade
// runs on the MVS (the arcade board, the core's ng_rom_t.mvs: backup RAM,
// calendar, test button) when sfix.sfix and sm1.sm1 are found (loose or in
// MAME's neogeo.zip, mvsFile()), which the MVS's BIOS side needs with the
// UniBIOS too (its text, its sounds); without them on the AES in
// the UniBIOS's arcade mode. Kept in SAVEDIR/NEOGEO.CFG with the time of the
// MVS's calendar: the board has no clock of its own, so the calendar goes on
// from where it was when a game's backup RAM was last saved (the first time
// from the build's date). Saving a change loads the BIOS again and starts
// the game afresh. On the MVS, Select inserts a coin and the Test menu row
// presses the test button; on the AES the UniBIOS makes Select a coin itself.
//
// The UniBIOS reads its region and mode at power on only, from the memory
// card on the AES and from the backup RAM on the MVS, so they are written
// there when a game starts (uniApply()); changed in the UniBIOS's own menu
// (A+B+C at its splash screen), they become the rows' (uniFollow()).
// ---------------------------------------------------------------------------
#define CFG_FILE SAVEDIR "/NEOGEO.CFG"
// The discs' BIOS (a row of the menu, "cdbios=" in NEOGEO.CFG): the first
// one found in BIOSDIR (the UniBIOS CD first, see cdBiosNames), or one kind
enum
{
    CD_BIOS_AUTO,
    CD_BIOS_UNI,
    CD_BIOS_CDZ,
    CD_BIOS_TOP,
    CD_BIOS_FRONT,
    CD_BIOS_CHOICES
};
static const char *const cdBiosChoiceNames[] = {"Auto", "UniBIOS", "CDZ", "Top loader", "Front loader"};
static const char *const cdBiosWords[] = {"auto", "unibios", "cdz", "top", "front"};
static int cdBiosChoice = CD_BIOS_AUTO;
// The list's view (SELECT in the carousel, "view=" in NEOGEO.CFG): all the
// games, the cartridges or the Neo Geo CD's discs; with only one kind on the
// card always all
enum
{
    VIEW_ALL,
    VIEW_CARTRIDGES,
    VIEW_DISCS,
    VIEWS
};
static const char *const viewWords[] = {"all", "cartridges", "discs"};
static int listView = VIEW_ALL;
#define MVS_SFIX_SIZE 0x20000u
#define MVS_SM1_SIZE 0x20000u // of which the Z80 sees the first 32 KB
#define MVS_SM1_KEEP 0x8000u
static bool systemChanged = false; // the BIOS to load again (after the menu)
static bool cfgChanged = false;    // NEOGEO.CFG to write (after the menu)
static bool testRequested = false; // the Test menu row chosen
static int testHold = 0;           // frames the test button is still held
static uint8_t *mvsSfix, *mvsSm1;  // PSRAM, while the MVS is loaded
static const char *const regionNames[] = {"Europe", "USA", "Japan"}; // the rows' order
static const int regionCodes[] = {2, 1, 0};                         // the UniBIOS's codes
static const char *const regionWords[] = {"japan", "usa", "europe"}; // by code, in NEOGEO.CFG

// 0 Sunday (Sakamoto's method)
static int weekday(int y, int m, int d)
{
    static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3)
        y--;
    return (y + y / 4 - y / 100 + y / 400 + t[(m - 1) % 12] + d) % 7;
}

// the build's date and time: the calendar's start the first time
static void buildClock()
{
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4] = {};
    int d = 1, y = 2026, h = 12, mi = 0, s = 0;
    sscanf(__DATE__, "%3s %d %d", mon, &d, &y);
    sscanf(__TIME__, "%d:%d:%d", &h, &mi, &s);
    const char *p = strstr(months, mon);
    const int m = p ? (int)(p - months) / 3 + 1 : 1;
    const int c[7] = {y, m, d, weekday(y, m, d), h, mi, s};
    memcpy(mvsClock, c, sizeof(c));
}

// NEOGEO.CFG: "region=europe|usa|japan", "mode=console|arcade",
// "clock=YYYYMMDDhhmmss", "cdbios=auto|unibios|cdz|top|front",
// "view=all|cartridges|discs"
static void readConfig()
{
    buildClock();
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    char buf[160] = {};
    UINT br = 0;
    if (fil && f_open(fil, CFG_FILE, FA_READ) == FR_OK)
    {
        f_read(fil, buf, sizeof(buf) - 1, &br);
        f_close(fil);
    }
    Frens::f_free(fil);
    buf[br] = 0;
    for (char *line = strtok(buf, "\r\n"); line; line = strtok(nullptr, "\r\n"))
    {
        if (!strncmp(line, "mode=", 5))
            arcadeMode = strcasecmp(line + 5, "arcade") == 0;
        else if (!strncmp(line, "region=", 7))
        {
            for (int c = 0; c < 3; c++)
                if (strcasecmp(line + 7, regionWords[c]) == 0)
                    uniRegion = c;
        }
        else if (!strncmp(line, "cdbios=", 7))
        {
            for (int c = 0; c < CD_BIOS_CHOICES; c++)
                if (strcasecmp(line + 7, cdBiosWords[c]) == 0)
                    cdBiosChoice = c;
        }
        else if (!strncmp(line, "view=", 5))
        {
            for (int v = 0; v < VIEWS; v++)
                if (strcasecmp(line + 5, viewWords[v]) == 0)
                    listView = v;
        }
        else if (!strncmp(line, "clock=", 6))
        {
            int y, m, d, h, mi, s;
            if (sscanf(line + 6, "%4d%2d%2d%2d%2d%2d", &y, &m, &d, &h, &mi, &s) == 6 && y >= 2000 && y < 2100 &&
                m >= 1 && m <= 12 && d >= 1 && d <= 31 && h < 24 && mi < 60 && s < 60)
            {
                const int c[7] = {y, m, d, weekday(y, m, d), h, mi, s};
                memcpy(mvsClock, c, sizeof(c));
            }
        }
    }
    printf("UniBIOS: %s mode, region %s; discs' BIOS %s; list %s%s\n", arcadeMode ? "arcade" : "console",
           regionWords[uniRegion], cdBiosWords[cdBiosChoice], viewWords[listView], br ? "" : " (no " CFG_FILE ")");
}

static void writeConfig()
{
    if (!sdOk)
        return;
    f_mkdir(GAMESAVEDIR);
    f_mkdir(SAVEDIR);
    char buf[160];
    const int n = snprintf(buf, sizeof(buf), "region=%s\nmode=%s\nclock=%04d%02d%02d%02d%02d%02d\ncdbios=%s\nview=%s\n",
                           regionWords[uniRegion], arcadeMode ? "arcade" : "console", mvsClock[0], mvsClock[1],
                           mvsClock[2], mvsClock[4], mvsClock[5], mvsClock[6], cdBiosWords[cdBiosChoice],
                           viewWords[listView]);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    UINT bw = 0;
    // over what is there (its cluster kept: a backup RAM save writes it too)
    if (fil && f_open(fil, CFG_FILE, FA_WRITE | FA_OPEN_ALWAYS) == FR_OK)
    {
        if (f_write(fil, buf, (UINT)n, &bw) == FR_OK && bw == (UINT)n)
            f_truncate(fil);
        f_close(fil);
    }
    Frens::f_free(fil);
}

// The UniBIOS's settings where it keeps them: on a memory card it formatted
// ("V2" at its start), byte 2 0x02 | 0x80 in arcade mode, byte 3 the region
// as a digit; in the MVS's backup RAM it set up (the same "V2", in the
// file's byte order "2V"), byte 2 the region, byte 3 0x80 in arcade mode.
static int uniSetRegion = -1;    // what the game was started with: -1 none
static bool uniSetArcade = false;
static bool uniPending = false;  // the MVS's backup RAM not set up by the UniBIOS yet
static int uniWait = 0;          // frames since it was
static bool uniPowerCycle = false; // the machine to be turned off and on (processPerFrame())

static bool uniCardRead(int *region, bool *arcade)
{
    if (!memcard || memcard[0] != 'V' || memcard[1] != '2' || memcard[3] < '0' || memcard[3] > '2')
        return false;
    *region = memcard[3] - '0';
    *arcade = (memcard[2] & 0x80) != 0;
    return true;
}

static bool uniBackupRead(int *region, bool *arcade)
{
    const uint8_t *b = (const uint8_t *)backupRam;
    if (!b || b[0] != '2' || b[1] != 'V' || b[2] > 2 || (b[3] & 0x7f))
        return false;
    *region = b[2];
    *arcade = (b[3] & 0x80) != 0;
    return true;
}

// The rows' region and mode into the game just started (before its first
// frame): its card on the AES, its backup RAM on the MVS - a new one (or one
// another BIOS set up) after the UniBIOS has set it up, see uniTick()
static void uniApply()
{
    uniSetRegion = -1;
    uniPending = false;
    uniPowerCycle = false;
    if (mvsLoaded)
    {
        int r;
        bool a;
        if (!uniBackupRead(&r, &a))
        {
            uniPending = true;
            uniWait = 0;
            printf("  UniBIOS: the backup RAM is set up by it first\n");
            return;
        }
        uint8_t *b = (uint8_t *)backupRam;
        b[2] = (uint8_t)uniRegion;
        b[3] = 0x80;
        backupSectors[0] |= 1; // (saved with the game's next change)
    }
    else
    {
        int r;
        bool a;
        if (!uniCardRead(&r, &a))
        {
            printf("  UniBIOS: the memory card is not formatted; its region and mode are its own\n");
            return;
        }
        memcard[2] = (uint8_t)((memcard[2] & 0x7f) | (arcadeMode ? 0x80 : 0));
        memcard[3] = (uint8_t)('0' + uniRegion);
    }
    uniSetRegion = uniRegion;
    uniSetArcade = mvsLoaded || arcadeMode;
}

// A frame of the game's on the MVS: a backup RAM the UniBIOS has just set up
// (as for Europe in arcade mode) gets the rows' region, and the machine is
// turned off and on, as the UniBIOS reads it at power on only
static void uniTick()
{
    if (!uniPending)
        return;
    int r;
    bool a;
    if (!uniBackupRead(&r, &a) || ++uniWait < 30)
        return;
    uniPending = false;
    uniSetRegion = uniRegion;
    uniSetArcade = true;
    if (r == uniRegion && a)
        return;
    uint8_t *b = (uint8_t *)backupRam;
    b[2] = (uint8_t)uniRegion;
    b[3] = 0x80;
    backupSectors[0] |= 1;
    uniPowerCycle = true;
    printf("UniBIOS: the backup RAM set up; region %s, the machine turned off and on\n", regionWords[uniRegion]);
}

// Whether the region or mode differs from what the game was started with:
// changed in the UniBIOS's own menu
static bool uniNow(int *region, bool *arcade)
{
    if (uniSetRegion < 0 || uniPending)
        return false;
    if (!(cdOn ? uniBramRead(region, arcade) : mvsLoaded ? uniBackupRead(region, arcade) : uniCardRead(region, arcade)))
        return false;
    return *region != uniSetRegion || *arcade != uniSetArcade;
}

static bool uniChanged()
{
    int r;
    bool a;
    return uniNow(&r, &a);
}

// ... which then become the rows' (when the card or the backup RAM is saved;
// NEOGEO.CFG written when `write`, else by the caller)
static bool uniFollow(bool write)
{
    int r;
    bool a;
    if (!uniNow(&r, &a))
        return false;
    uniSetRegion = uniRegion = r;
    uniSetArcade = arcadeMode = a;
    if (write)
        writeConfig();
    printf("UniBIOS: changed in its menu: %s mode, region %s (from the next start)\n", a ? "arcade" : "console",
           regionWords[r]);
    return true;
}

// The rows: region, mode, and with the MVS running its test button. A
// change takes effect when the menu is left (systemChanged).
static const char *const modeNames[] = {"Console", "Arcade"};
static const char *const testNames[] = {"No", "Open"};
static int regionGet()
{
    for (int i = 0; i < 3; i++)
        if (regionCodes[i] == uniRegion)
            return i;
    return 0;
}
static void regionSet(int choice)
{
    if (regionCodes[choice] != uniRegion)
    {
        uniRegion = regionCodes[choice];
        systemChanged = cfgChanged = true;
    }
}
static int modeGet()
{
    return arcadeMode ? 1 : 0;
}
static void modeSet(int choice)
{
    if ((choice == 1) != arcadeMode)
    {
        arcadeMode = choice == 1;
        systemChanged = cfgChanged = true;
    }
}
static int testGet()
{
    return 0;
}
static void testSet(int choice)
{
    if (choice == 1)
        testRequested = true;
}
static void setSystemRows();
#define ROW_REGION {"Region", "The UniBIOS's region. Restarts game", 3, regionNames, 0, regionGet, regionSet}
#define ROW_MODE {"Mode", "Console (AES) or arcade. Restarts game", 2, modeNames, 0, modeGet, modeSet}
#define ROW_TEST {"Test menu", "The MVS BIOS's menu (its test button)", 2, testNames, 0, testGet, testSet}

static void freeMvs()
{
    psramFree(mvsSfix);
    psramFree(mvsSm1);
    psramFree(backupRam);
    mvsSfix = mvsSm1 = nullptr;
    backupRam = nullptr;
    mvsLoaded = false;
}

// The MVS's sfix.sfix and sm1.sm1 (mvsFile())
static bool loadMvs()
{
    if (!mvsSfix)
        mvsSfix = (uint8_t *)psramAlloc(MVS_SFIX_SIZE);
    if (!mvsSm1)
        mvsSm1 = (uint8_t *)psramAlloc(MVS_SM1_KEEP);
    if (!backupRam)
        backupRam = (uint16_t *)psramAlloc(NG_BACKUP_WORDS * sizeof(uint16_t));
    if (!mvsSfix || !mvsSm1 || !backupRam)
        return false;
    char from[48];
    const bool sfix = mvsFile("sfix.sfix", mvsSfix, MVS_SFIX_SIZE, MVS_SFIX_SIZE, from, sizeof(from));
    printf("MVS: sfix.sfix: %s\n", from);
    const bool sm1 = mvsFile("sm1.sm1", mvsSm1, MVS_SM1_KEEP, MVS_SM1_SIZE, from, sizeof(from));
    printf("MVS: sm1.sm1: %s\n", from);
    if (sfix)
        ng_s_pack(mvsSfix, MVS_SFIX_SIZE);
    return sfix && sm1;
}

// The UniBIOS, with the MVS's files in arcade mode (and the rows that go
// with it)
static bool loadBios()
{
    backupSave(); // (a game's backup RAM before it is freed)
    backupGame = -1;
    const bool ok = loadUniBios();
    if (ok && arcadeMode)
    {
        mvsLoaded = loadMvs();
        if (!mvsLoaded)
            freeMvs();
    }
    else
        freeMvs();
    printf("System: %s, UniBIOS in %s mode, region %s%s\n", mvsLoaded ? "MVS" : "AES",
           arcadeMode ? "arcade" : "console", regionWords[uniRegion],
           arcadeMode && !mvsLoaded ? " (no sfix.sfix and sm1.sm1 for the MVS)" : "");
    setSystemRows();
    return ok;
}

// ---------------------------------------------------------------------------
// The optimized copy (ngo.h): made from the Darksoft files when the game is
// started and it is missing, not whole (a power cut while it was made) or
// made from other files; contiguous on the card where there is room for
// that (the samples' and, later, the graphics' reads while the game runs).
// ---------------------------------------------------------------------------
static ngo_header_t ngoHdr; // the started game's copy's

// Whether g's copy is whole and made from its files as they are now (its
// header into ngoHdr).
static bool ngoCurrent(int g)
{
    char path[80];
    ngoPath(g, path, sizeof(path));
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    UINT br = 0;
    bool ok = fil && f_open(fil, path, FA_READ) == FR_OK;
    if (ok)
    {
        ok = f_read(fil, &ngoHdr, sizeof(ngoHdr), &br) == FR_OK && br == sizeof(ngoHdr) && ngo_check(&ngoHdr) &&
             f_size(fil) >= ngoHdr.total && strcasecmp(ngoHdr.set, gameSet(g)) == 0 &&
             ngo_same_source(&ngoHdr, games[g].size, games[g].ngoOnly ? nullptr : games[g].stamp);
        f_close(fil);
    }
    Frens::f_free(fil);
    return ok;
}

struct NgoMake
{
    int g;
    FIL *src, *out;
    int srcRegion; // the region src is open for, or -1
    uint32_t shownKB;
    ngm_t *mame;   // a MAME set's files (ngmame.h), else nullptr
    int patchKind; // a .neo file's program to be patched (ngm_patch_program()), else 0
    uint8_t *pfix; // its first NGM_PATCH_BYTES, patched (PSRAM), once read
};

static int ngoReadFile(void *ctx, int r, uint32_t ofs, void *buf, uint32_t n)
{
    NgoMake *m = (NgoMake *)ctx;
    if (m->mame)
        return ngm_read(m->mame, r, ofs, buf, n);
    const Game &g = games[m->g];
    if (!g.neo[0] && r == R_VB && g.vbSplit)
    {
        r = R_VA; // V-B in vroma0, after V-A
        ofs += g.vbSplit;
    }
    if (!g.neo[0] && r == R_P && g.p1Ofs && ofs < g.p1Ofs && ofs + n > g.p1Ofs)
    {
        const uint32_t k = g.p1Ofs - ofs; // across prom's end
        return ngoReadFile(ctx, r, ofs, buf, k) && ngoReadFile(ctx, r, ofs + k, (uint8_t *)buf + k, n - k);
    }
    const bool p1 = !g.neo[0] && r == R_P && g.p1Ofs && ofs >= g.p1Ofs;
    if (p1)
        ofs -= g.p1Ofs; // in prom1
    const int file = g.neo[0] ? 0 : p1 ? R_COUNT : r; // a .neo file holds all the regions
    if (m->srcRegion != file)
    {
        if (m->srcRegion >= 0)
            f_close(m->src);
        m->srcRegion = -1;
        char path[sizeof(Game::neo) + 16];
        if (g.neo[0])
            snprintf(path, sizeof(path), ROMROOT "/%s", g.neo);
        else
            snprintf(path, sizeof(path), ROMROOT "/%s/%s", gameSet(m->g), p1 ? NGO_PROM1 : regionFile[r]);
        if (f_open(m->src, path, FA_READ) != FR_OK)
            return 0;
        m->srcRegion = file;
    }
    UINT br = 0;
    const bool ok = f_lseek(m->src, (g.neo[0] ? g.neoOfs[r] : 0) + ofs) == FR_OK &&
                    f_read(m->src, buf, n, &br) == FR_OK && br == n;
    if (ok && g.neo[0] && r == R_C)
        neo_c_order((uint8_t *)buf, n); // into Darksoft's order, which the packing takes
    return ok;
}

// A .neo file's program lacks Darksoft's patches for KOF '98's and Metal
// Slug X's protection checks: its first MB is read whole, patched and given
// from there.
static int ngoRead(void *ctx, int r, uint32_t ofs, void *buf, uint32_t n)
{
    NgoMake *m = (NgoMake *)ctx;
    if (!m->patchKind || r != R_P || ofs >= NGM_PATCH_BYTES)
        return ngoReadFile(ctx, r, ofs, buf, n);
    if (!m->pfix)
    {
        if (!(m->pfix = (uint8_t *)psramAlloc(NGM_PATCH_BYTES)) || !ngoReadFile(ctx, R_P, 0, m->pfix, NGM_PATCH_BYTES))
            return 0;
        ngm_patch_program(m->patchKind, m->pfix);
    }
    const uint32_t k = n < NGM_PATCH_BYTES - ofs ? n : NGM_PATCH_BYTES - ofs;
    memcpy(buf, m->pfix + ofs, k);
    return k == n || ngoReadFile(ctx, r, ofs + k, (uint8_t *)buf + k, n - k);
}

static int ngoWrite(void *ctx, uint32_t ofs, const void *buf, uint32_t n)
{
    NgoMake *m = (NgoMake *)ctx;
    UINT bw = 0;
    const bool ok = f_lseek(m->out, ofs) == FR_OK && f_write(m->out, buf, n, &bw) == FR_OK && bw == n;
    // the header (cleared first, whole last) on the card at once
    return ok && (ofs != 0 || f_sync(m->out) == FR_OK);
}

static void ngoProgress(void *ctx, uint32_t done, uint32_t total)
{
    NgoMake *m = (NgoMake *)ctx;
    drawLoadBar(done, total);
    const uint32_t kb = done / 1024;
    if (kb / 1024 != m->shownKB / 1024)
    {
        char line[41];
        snprintf(line, sizeof(line), "%lu of %lu MB", (unsigned long)(kb / 1024), (unsigned long)(total >> 20));
        screenText(-1, 21, "                    ", SCR_FG, SCR_BG);
        screenText(-1, 21, line, SCR_FG, SCR_BG);
    }
    m->shownKB = kb;
    tuh_task();
}

#define NGO_BUFFER (256 * 1024) // the making's pieces (PSRAM)

// Makes g's copy when it is not current; 0 when it is then, else what went
// wrong (the failure screen's line).
static const char *ensureNgo(int g)
{
    if (ngoCurrent(g))
        return nullptr;
    if (games[g].ngoOnly)
        return "Its optimized copy is damaged.";
    const uint64_t t0 = Frens::time_us();
    ngo_header_t h;
    ngo_layout(&h, gameSet(g), games[g].size, games[g].stamp);
    char path[80];
    ngoPath(g, path, sizeof(path));
    // room: the card's free space and the copy there now (replaced)
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    const uint64_t old = fno && f_stat(path, fno) == FR_OK ? fno->fsize : 0;
    Frens::f_free(fno);
    DWORD freeClusters = 0;
    FATFS *fs = nullptr;
    if (f_getfree(ROMROOT, &freeClusters, &fs) != FR_OK || !fs)
        return "The SD card could not be read.";
    const uint64_t room = (uint64_t)freeClusters * fs->csize * 512 + old;
    if (room < (uint64_t)h.total + 64 * 1024)
    {
        printf("%s: the copy needs %lu KB, the card has %lu KB\n", gameTitle(g), (unsigned long)(h.total / 1024),
               (unsigned long)(room / 1024));
        return "The SD card has no room for its copy.";
    }
    screenClear(SCR_BG);
    screenText(-1, 11, gameTitle(g), SCR_FILE, SCR_BG);
    drawLoadBar(0, 1);
    screenText(-1, 18, "Preparing the game for this board", SCR_FG, SCR_BG); // below the bar (lines 124-133)
    screenText(-1, 19, "(the first time only)...", SCR_FG, SCR_BG);
    // ngoTool (tools/ngotool) makes the same copies on a PC; below the
    // progress line (ngoProgress(), line 21)
    screenText(-1, 23, "Tip: prepare all your games at once", SCR_TIP, SCR_BG);
    screenText(-1, 24, "on a PC with ngoTool, from the", SCR_TIP, SCR_BG);
    screenText(-1, 25, "picoNeoGeo releases on GitHub.", SCR_TIP, SCR_BG);
    printf("Making %s: %lu KB\n", path, (unsigned long)(h.total / 1024));
    NgoMake m = {g, (FIL *)Frens::f_malloc(sizeof(FIL)), (FIL *)Frens::f_malloc(sizeof(FIL)), -1, ~0u, nullptr, 0, nullptr};
    if (games[g].src == SRC_NEO && games[g].id >= 0 && games[g].size[R_P] >= NGM_PATCH_BYTES &&
        ngm_patch_needed(ng_games[games[g].id].mame))
        m.patchKind = ng_games[games[g].id].mame;
    uint8_t *buf = (uint8_t *)psramAlloc(NGO_BUFFER);
    const char *failed = nullptr;
    bool contiguous = false;
    static char why[39]; // a MAME set's reason (the failure screen's line, 38 letters)
    const bool mame = games[g].src == SRC_MAMEDIR || games[g].src == SRC_ZIP;
    if (mame)
    {
        char err[96];
        if (!(m.mame = mameOpen(games[g], false, err, sizeof(err))))
        {
            printf("%s: %s\n", path, err);
            snprintf(why, sizeof(why), "%s", err);
            failed = why;
        }
    }
    if (failed)
        ;
    else if (!m.src || !m.out || !buf)
        failed = "It does not fit this board's PSRAM.";
    else if (f_open(m.out, path, FA_READ | FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        failed = "Its copy could not be made on the SD card.";
    else
    {
        // its clusters taken now, in one piece when the card has one
        contiguous = f_expand(m.out, h.total, 1) == FR_OK;
        if (!contiguous && (f_lseek(m.out, h.total) != FR_OK || f_tell(m.out) != h.total))
            failed = "The SD card has no room for its copy.";
        else if (f_sync(m.out) != FR_OK)
            failed = "Its copy could not be made on the SD card.";
        if (!failed)
        {
            const ngo_io_t io = {&m, ngoRead, ngoWrite, ngoProgress, buf, NGO_BUFFER};
            if (const char *made = ngo_make(&io, &h))
            {
                failed = strcmp(made, "read") == 0 ? "Its files could not be read." : "Its copy could not be written.";
                if (m.mame && ngm_error(m.mame)[0])
                {
                    printf("%s: %s\n", path, ngm_error(m.mame));
                    snprintf(why, sizeof(why), "%s", ngm_error(m.mame));
                    failed = why;
                }
            }
        }
        if (f_close(m.out) != FR_OK && !failed)
            failed = "Its copy could not be written.";
    }
    if (m.srcRegion >= 0)
        f_close(m.src);
    if (m.mame)
    {
        uint32_t restarts = 0, inflated = 0;
        ngm_counts(m.mame, &restarts, &inflated);
        printf("  MAME set: %lu MB inflated, %lu times a file from its start again\n",
               (unsigned long)(inflated >> 20), (unsigned long)restarts);
        ngm_close(m.mame);
    }
    psramFree(m.pfix);
    psramFree(buf);
    Frens::f_free(m.out);
    Frens::f_free(m.src);
    printf("Made %s in %lu ms (%s): %s\n", path, (unsigned long)((Frens::time_us() - t0) / 1000),
           contiguous ? "contiguous" : "in pieces", failed ? failed : "done");
    if (!failed && !ngoCurrent(g))
        failed = "Its copy could not be written.";
    if (!failed)
        printf("  data CRC %08lx\n", (unsigned long)ngoHdr.data_crc);
    drawLoadingScreen(g);
    return failed;
}

// ---------------------------------------------------------------------------
// Before initAll(): no restart of picoNeoGeo is a ROM picked in the browser
// (the SDK's watchdog_enable() mark, which initAll() takes for one).
// ---------------------------------------------------------------------------
static void clearRestartMark()
{
    watchdog_hw->scratch[4] = 0;
}

// ---------------------------------------------------------------------------
// Flash: a game that does not fit PSRAM has its regions that do not fit
// (the largest, the graphics or the samples) copied into flash, where the
// machine reads them through the XIP cache. A header in the slot's first
// sector names the game and its files (sizes and dates): the copy is made
// again only when another game is started, its files change, or something
// else was written there (pico-bootLoader flashing a larger application).
//
// The slot is the flash after the program and its settings sector, as
// pico_shared places a ROM in flash on a board without PSRAM, to the end of
// the chip (up to the 16 MB XIP reaches). It is written while the machine is
// stopped: core1 then runs only the display's interrupt, from SRAM.
// ---------------------------------------------------------------------------
#define FLASH_PART_MAGIC 0x4f45474eu // "NGEO"
#define FLASH_PART_LAYOUT 3u         // the regions' format (3: sprites and fix packed); a change invalidates every copy
#define FLASH_PART_HEADER 4096u      // a sector for the header, the data after it
#define FLASH_PART_WINDOW 0x200000u  // the bytes read into PSRAM at a time

struct FlashPartHeader
{
    uint32_t magic, layout;
    char set[16];
    uint32_t mask; // the regions in flash, in Region order
    uint32_t size[R_COUNT], stamp[R_COUNT];
    uint32_t crcData; // the data as written
};

static uintptr_t flashBase = 0; // the header's XIP address, or 0: no room
static uint32_t flashRoom = 0;  // the bytes for data after the header

static void openFlashPart()
{
    const uint32_t exp = Frens::storage_get_flash_jedec_id() & 0xff;
    const uint32_t chip = exp >= 20 && exp < 32 ? (1u << exp) : 0;
    const uintptr_t start = (FLASHPARAM_ADDRESS + FLASH_SECTOR_SIZE + 0xffff) & ~(uintptr_t)0xffff;
    uintptr_t end = XIP_BASE + (chip > 16u * 1024 * 1024 ? 16u * 1024 * 1024 : chip);
    if (end > XIP_BASE + FLASH_RESERVED_TOP)
        end -= FLASH_RESERVED_TOP;
    if (end <= start + FLASH_PART_HEADER)
        return;
    flashBase = start;
    flashRoom = (uint32_t)(end - start - FLASH_PART_HEADER) & ~0xfffu;
    printf("Flash for the games' data: %lu KB at 0x%08lx\n", (unsigned long)(flashRoom / 1024), (unsigned long)start);
}

// Where a game's regions go (planGame()): the first flash[r] bytes of region
// r in flash, the next psram[r] in PSRAM. A region is whole when the two add
// up to its size; only the graphics are split between the two, and only the
// samples are cut short (the rest plays as silence: a game too large for the
// board, for now).
struct Plan
{
    uint32_t flash[R_COUNT], psram[R_COUNT];
    uint32_t missing; // the bytes in neither
    // The samples through a cache of this many bytes, read from the card while
    // the game runs (ng_vcache.h): psram[R_VA] and psram[R_VB] are its first
    // blocks. 0: the samples whole (or cut short: missing).
    uint32_t vcache;
    // The graphics paged (ng_cpager.h): flash[R_C] of them in flash, the rest
    // read from the card into a cache of this many bytes in PSRAM as the
    // pictures need them (psram[R_C] 0). 0: not paged.
    uint32_t ccache;
};

// A region's place in the slot's data: the regions in flash in Region order,
// each from a 4 KB boundary.
static uint32_t flashRegionOfs(const uint32_t *flen, int region)
{
    uint32_t ofs = 0;
    for (int r = 0; r < region; r++)
        ofs += (flen[r] + 0xfff) & ~0xfffu;
    return ofs;
}

static uint32_t flashBytes(const uint32_t *flen)
{
    return flashRegionOfs(flen, R_COUNT);
}

static void flashPartHeaderFor(FlashPartHeader *h, int g, const uint32_t *flen)
{
    memset(h, 0, sizeof(*h));
    h->magic = FLASH_PART_MAGIC;
    h->layout = FLASH_PART_LAYOUT;
    strncpy(h->set, gameSet(g), sizeof(h->set) - 1);
    for (int r = 0; r < R_COUNT; r++)
        if (flen[r])
        {
            h->mask |= 1u << r;
            h->size[r] = flen[r];
            h->stamp[r] = games[g].stamp[r];
        }
}

// Whether flash holds the regions' parts, whole (their CRC: about a second
// for 8 MB).
static bool flashPartValid(int g, const uint32_t *flen)
{
    if (!flashBase)
        return false;
    FlashPartHeader want;
    flashPartHeaderFor(&want, g, flen);
    const FlashPartHeader *have = (const FlashPartHeader *)flashBase;
    if (memcmp(have, &want, offsetof(FlashPartHeader, crcData)) != 0)
        return false;
    const uint8_t *data = (const uint8_t *)(flashBase + FLASH_PART_HEADER);
    return (uint32_t)mz_crc32(MZ_CRC32_INIT, data, flashBytes(flen)) == have->crcData;
}

// After a copy into flash the board restarts and starts the game at once:
// while flash is erased the interrupts are off (up to ~0.2 s a block), the
// USB host sends no frames, and on the Fruit Jam the onboard hub, and the
// controller behind it, then stay suspended (pico_shared's ROM writer does
// the same restart). The game to start goes in watchdog scratch 0 and 1
// (the SDK uses 4-7, pico_shared 6 and 7 for pico-bootLoader), which a power
// cycle clears; by its folder's name (a hash), which does not change when
// games are added.
#define START_AFTER_RESTART 0x4f45474eu // "NGEO"

// FNV-1a of the folder's name, case ignored
static uint32_t folderHash(int g)
{
    uint32_t h = 2166136261u;
    for (const char *c = games[g].folder; *c; c++)
        h = (h ^ (uint8_t)tolower((unsigned char)*c)) * 16777619u;
    return h;
}

static void __attribute__((noreturn)) restartToStart(int g)
{
    watchdog_hw->scratch[0] = START_AFTER_RESTART;
    watchdog_hw->scratch[1] = folderHash(g);
    printf("Restarting to start %s\n", gameTitle(g));
    sleep_ms(20); // the message out
    // watchdog_enable(): pico-bootLoader resumes the application after it
    watchdog_enable(1, true);
    while (true)
        tight_loop_contents();
}

// The game the board restarted for, or -1.
static int takeRestartStart()
{
    if (watchdog_hw->scratch[0] != START_AFTER_RESTART)
        return -1;
    watchdog_hw->scratch[0] = 0;
    const uint32_t h = watchdog_hw->scratch[1];
    for (int g = 0; g < ngames; g++)
        if (folderHash(g) == h)
            return g;
    return -1;
}

// While core0 erases or programs flash the QMI reads neither flash nor
// PSRAM, and core1 goes on (the display): its loop (soundTask()) reaches code
// and data there (the sound's, the drawing's), so it is held at its start meanwhile. It is
// held too while a game is set up (startGame()): out of the drawing and the
// samples' reader, whose state that resets.
static volatile bool core1Hold = false, core1Held = false;

static void holdCore1(bool on)
{
    if (!on)
    {
        core1Hold = false;
        return;
    }
    core1Held = false;
    __dmb();
    core1Hold = true;
    const uint32_t t0 = time_us_32();
    while (!core1Held && time_us_32() - t0 < 200000)
        tight_loop_contents();
}

// Programmed through SRAM in 4 KB pieces: while flash is programmed the QMI
// is out of XIP mode, and PSRAM, on the same QMI, cannot be read. The
// machine's work RAM is idle then (ng_scratch).
#define FLASH_PIECE 4096u

// Reads the regions' parts for flash (their first flen[r] bytes) from the
// optimized copy a window at a time into PSRAM and copies each into the slot, with
// pico_shared's progress screen; the header last, so that an interrupted
// copy is not taken for a whole one. 0 when done, else what went wrong (the
// failure screen's line).
static const char *writeFlashPart(int g, const uint32_t *flen)
{
    const uint32_t size = flashBytes(flen);
    if (!flashBase || size > flashRoom)
        return "It needs more flash than this board has.";
    uint8_t *const buf = (uint8_t *)psramAlloc(FLASH_PART_WINDOW);
    if (!buf)
        return "It does not fit this board's PSRAM.";
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    FlashPartHeader h;
    flashPartHeaderFor(&h, g, flen);
    mz_ulong crc = MZ_CRC32_INIT;
    const uint32_t ofs = (uint32_t)(flashBase - XIP_BASE);
    const uint32_t span = (FLASH_PART_HEADER + size + 0xffff) & ~0xffffu;
    printf("Copying %s into flash: %lu KB\n", gameTitle(g), (unsigned long)(size / 1024));
    Frens::flashProgressBegin("Copying game data to flash memory", gameTitle(g));
    holdCore1(true);
    uint32_t scratchSize;
    uint8_t *const flashBounce = (uint8_t *)ng_scratch(&scratchSize);
    const uint32_t STEP = 0x10000, PIECE = FLASH_PIECE;
    uint32_t erased = 0;
    const char *failed = nullptr;
    char path[80];
    ngoPath(g, path, sizeof(path));
    if (!fil || f_open(fil, path, FA_READ) != FR_OK)
        failed = "Its files could not be read.";
    for (int r = 0; r < R_COUNT && !failed; r++)
    {
        if (!flen[r])
            continue;
        if (f_lseek(fil, ngoHdr.ofs[r]) != FR_OK)
        {
            failed = "Its files could not be read.";
            break;
        }
        const uint32_t base = flashRegionOfs(flen, r), rsize = flen[r];
        const uint32_t padded = (rsize + 0xfff) & ~0xfffu;
        for (uint32_t w = 0; w < padded && !failed; w += FLASH_PART_WINDOW)
        {
            const uint32_t n = padded - w < FLASH_PART_WINDOW ? padded - w : FLASH_PART_WINDOW;
            const uint32_t have = w >= rsize ? 0 : (rsize - w < n ? rsize - w : n);
            UINT br = 0;
            if (have && (f_read(fil, buf, have, &br) != FR_OK || br != have))
            {
                failed = "Its files could not be read.";
                break;
            }
            memset(buf + have, 0xff, n - have);
            crc = mz_crc32(crc, buf, n);
            for (uint32_t k = 0; k < n; k += PIECE)
            {
                const uint32_t at = FLASH_PART_HEADER + base + w + k; // in the slot
                while (erased < span && erased < at + PIECE)
                {
                    const uint32_t e = span - erased < STEP ? span - erased : STEP;
                    Frens::flashEraseSafe(ofs + erased, e);
                    tuh_task();
                    erased += e;
                }
                memcpy(flashBounce, buf + k, PIECE);
                Frens::flashProgramSafe(ofs + at, flashBounce, PIECE);
                tuh_task();
                if (((at + PIECE) & (STEP - 1)) == 0)
                    Frens::flashProgressUpdate(at + PIECE, span);
            }
        }
    }
    if (fil && fil->obj.fs)
        f_close(fil);
    Frens::f_free(fil);
    psramFree(buf);
    if (!failed)
    {
        h.crcData = (uint32_t)crc;
        memset(flashBounce, 0xff, 256);
        memcpy(flashBounce, &h, sizeof(h));
        Frens::flashProgramSafe(ofs, flashBounce, 256);
    }
    xip_cache_invalidate_range(ofs, span);
    holdCore1(false);
    if (!failed && !flashPartValid(g, flen))
        failed = "It could not be copied into flash.";
    Frens::flashProgressEnd(!failed);
    return failed;
}

// ---------------------------------------------------------------------------
// Starting a game
// ---------------------------------------------------------------------------
static void waitSound();
static void soundStart();
// The samples streamed (Plan::vcache): core1 looks at each frame's log when it
// is posted, and makes its sound once the next one is posted (a frame later),
// so the blocks its key-ons start with have a frame to be read in.
static volatile bool vstreamOn = false;
static void paceFrame(bool init);

// The regions of the game running in PSRAM: freed before another game is
// loaded (the machine is not running then).
static uint8_t *psramRegion[R_COUNT];
static void *vcacheTables; // the samples' cache's (Plan::vcache)
static void *cpagerTables; // the graphics' pager's (Plan::ccache)
// the card read while the game runs (the samples streamed, the graphics paged)
static bool cardOn = false;

static uint16_t *cartRam; // the PVC's RAM (NG_CART_RAM_WORDS), PSRAM, while its game is loaded

static void cdFree(); // the Neo Geo CD's (below)

static void freePsramRegions()
{
    cdFree();
    for (int r = 0; r < R_COUNT; r++)
    {
        psramFree(psramRegion[r]);
        psramRegion[r] = nullptr;
    }
    psramFree(cartRam);
    cartRam = nullptr;
    psramFree(vcacheTables);
    vcacheTables = nullptr;
    psramFree(cpagerTables);
    cpagerTables = nullptr;
}

// The order the regions are given PSRAM in, the most read first: what does
// not fit goes into flash.
static const int regionOrder[R_COUNT] = {R_P, R_M1, R_S, R_C, R_VA, R_VB};
// PSRAM kept free for the loader's buffers
#define PSRAM_SPARE (96 * 1024)

// The largest block PSRAM can give now, in 4 KB.
static uint32_t psramLargest()
{
    uint32_t lo = 0, hi = 8u * 1024 * 1024;
    while (hi - lo > 4096)
    {
        const uint32_t mid = ((lo + hi) / 2) & ~0xfffu;
        void *p = psramAlloc(mid);
        if (p)
            lo = mid;
        else
            hi = mid;
        psramFree(p);
    }
    return lo;
}

// The regions that go into flash: those that do not fit PSRAM in
// regionOrder, tried and given back.
static uint32_t planFlash(int g)
{
    void *blk[R_COUNT] = {};
    uint32_t mask = 0;
    void *spare = psramAlloc(PSRAM_SPARE);
    for (int k = 0; k < R_COUNT; k++)
    {
        const int r = regionOrder[k];
        if (!games[g].size[r])
            continue;
        if (!(blk[r] = psramAlloc(games[g].size[r])))
            mask |= 1u << r;
    }
    for (int r = 0; r < R_COUNT; r++)
        psramFree(blk[r]);
    psramFree(spare);
    if (!spare)
        mask = 0xffffffffu;
    return mask;
}

// The graphics paged (ng_cpager.h): pages of 2 KB, a cache of 3 MB (at least
// 1 MB); the samples' cache at least 1 MB.
#define CPAGE_SHIFT 11
// A test build (cmake -DNG_PAGE_TEST_KB=N): every game whose graphics are
// larger than N KB paged, with only N KB of them in flash.
#ifndef NG_PAGE_TEST_KB
#define NG_PAGE_TEST_KB 0
#endif
#define CCACHE_WANT (3u * 1024 * 1024)
#define CCACHE_MIN (1u * 1024 * 1024)
#define VCACHE_MIN (1u * 1024 * 1024)

// A game whose graphics do not fit: as many of them in flash as go, the rest
// paged from the card (Plan::ccache). The program, the Z80's and the fix
// layer in PSRAM, or the program in flash when that leaves the caches too
// little; the samples whole beside the graphics' cache, else through a cache
// of their own. PSRAM is tried in the order startGame() takes it.
static bool planPaged(int g, Plan *pl)
{
    const uint32_t *size = games[g].size;
    const uint32_t vsize = size[R_VA] + size[R_VB];
    if (!flashBase || size[R_C] % NG_VBLK || size[R_VA] % NG_VBLK || size[R_VB] % NG_VBLK)
        return false;
    for (int pInFlash = 0; pInFlash < 2; pInFlash++)
    {
        memset(pl, 0, sizeof(*pl));
        (pInFlash ? pl->flash : pl->psram)[R_P] = size[R_P];
        pl->psram[R_M1] = size[R_M1];
        pl->psram[R_S] = size[R_S];
        const uint32_t pflash = (pl->flash[R_P] + 0xfff) & ~0xfffu;
        if (pflash + NG_VBLK > flashRoom)
            continue;
        pl->flash[R_C] = (flashRoom - pflash) & ~(NG_VBLK - 1);
        if (NG_PAGE_TEST_KB && pl->flash[R_C] > NG_PAGE_TEST_KB * 1024u)
            pl->flash[R_C] = NG_PAGE_TEST_KB * 1024u;
        if (pl->flash[R_C] >= size[R_C])
            return false; // it fits as it is (planGame())
        void *blk[R_COUNT] = {}, *spare = psramAlloc(PSRAM_SPARE), *c = nullptr, *v = nullptr, *vt = nullptr,
             *ct = nullptr;
        bool ok = spare != nullptr;
        for (int r = 0; r < R_COUNT && ok; r++)
            if (pl->psram[r])
                ok = (blk[r] = psramAlloc(pl->psram[r])) != nullptr;
        const uint32_t room = ok ? psramLargest() : 0;
        const uint32_t ctb = ng_cpager_table_bytes(size[R_C], pl->flash[R_C], CPAGE_SHIFT,
                                                   CCACHE_WANT >> CPAGE_SHIFT) + 64;
        uint32_t ccache = 0;
        if (ok && vsize + CCACHE_WANT + ctb + 16384 <= room)
        {
            // the samples whole: the graphics' cache all the rest
            ccache = (room - vsize - ctb - 16384) & ~((1u << CPAGE_SHIFT) - 1);
            pl->psram[R_VA] = size[R_VA];
            pl->psram[R_VB] = size[R_VB];
        }
        else if (ok)
        {
            const uint32_t vtb = ng_vcache_table_bytes(size[R_VA], size[R_VB], room / NG_VBLK) + 64;
            ccache = CCACHE_WANT;
            if (room < ccache + ctb + vtb + VCACHE_MIN + 16384)
                ccache = room > ctb + vtb + VCACHE_MIN + 16384 ? (room - ctb - vtb - VCACHE_MIN - 16384) : 0;
            ccache &= ~((1u << CPAGE_SHIFT) - 1);
            if (ccache >= CCACHE_MIN)
            {
                pl->vcache = (room - ccache - ctb - vtb - 16384) & ~(NG_VBLK - 1);
                pl->psram[R_VA] = size[R_VA] < pl->vcache ? size[R_VA] : pl->vcache;
                pl->psram[R_VB] = pl->psram[R_VA] == size[R_VA]
                                      ? (size[R_VB] < pl->vcache - size[R_VA] ? size[R_VB] : pl->vcache - size[R_VA])
                                      : 0;
            }
        }
        ok = ok && ccache >= CCACHE_MIN;
        if (ok)
        {
            // as startGame() takes them
            ok = (c = psramAlloc(ccache)) != nullptr;
            if (ok && pl->vcache)
                ok = (v = psramAlloc(pl->vcache)) != nullptr &&
                     (vt = psramAlloc(ng_vcache_table_bytes(size[R_VA], size[R_VB], pl->vcache / NG_VBLK))) != nullptr;
            else if (ok)
                for (int r = R_VA; r <= R_VB && ok; r++)
                    if (pl->psram[r])
                        ok = (blk[r] = psramAlloc(pl->psram[r])) != nullptr;
            ok = ok && (ct = psramAlloc(ng_cpager_table_bytes(size[R_C], pl->flash[R_C], CPAGE_SHIFT,
                                                              ccache >> CPAGE_SHIFT))) != nullptr;
        }
        psramFree(ct);
        psramFree(vt);
        psramFree(v);
        psramFree(c);
        for (int r = 0; r < R_COUNT; r++)
            psramFree(blk[r]);
        psramFree(spare);
        if (ok)
        {
            pl->ccache = ccache;
            return true;
        }
    }
    memset(pl, 0, sizeof(*pl));
    return false;
}

// Where the regions go: whole, PSRAM in regionOrder and the rest in flash;
// when that is more flash than there is, the program, the Z80's and the fix
// layer in PSRAM, the graphics in flash as far as they go and the rest in
// PSRAM, and the samples in what PSRAM is left (the rest silent). False when
// even that does not fit.
static bool planGame(int g, Plan *pl)
{
    if (NG_PAGE_TEST_KB && games[g].size[R_C] > NG_PAGE_TEST_KB * 1024u && planPaged(g, pl))
        return true;
    memset(pl, 0, sizeof(*pl));
    const uint32_t mask = planFlash(g);
    if (mask == 0xffffffffu)
        return false;
    for (int r = 0; r < R_COUNT; r++)
        (mask >> r & 1 ? pl->flash : pl->psram)[r] = games[g].size[r];
    if (!mask || (flashBase && flashBytes(pl->flash) <= flashRoom))
        return true;
    if (!flashBase)
        return false;
    memset(pl, 0, sizeof(*pl));
    const uint32_t *size = games[g].size;
    pl->flash[R_C] = size[R_C] < flashRoom ? size[R_C] : flashRoom;
    pl->psram[R_C] = size[R_C] - pl->flash[R_C];
    pl->psram[R_P] = size[R_P];
    pl->psram[R_M1] = size[R_M1];
    pl->psram[R_S] = size[R_S];
    void *blk[R_COUNT] = {};
    void *spare = psramAlloc(PSRAM_SPARE);
    bool ok = spare != nullptr;
    for (int r = 0; r < R_COUNT && ok; r++)
        if (pl->psram[r])
            ok = (blk[r] = psramAlloc(pl->psram[r])) != nullptr;
    // the samples: whole in what is left, or through a cache of it (read from
    // the card as they are played), or cut short
    const uint32_t room = ok ? psramLargest() : 0;
    const uint32_t tb = ng_vcache_table_bytes(size[R_VA], size[R_VB], room / NG_VBLK) + 64;
    if (ok && size[R_VA] + size[R_VB] > room && size[R_VA] % NG_VBLK == 0 && size[R_VB] % NG_VBLK == 0 &&
        room > tb + 8192 + 256 * 1024)
    {
        const uint32_t cache = (room - tb - 8192) & ~(NG_VBLK - 1);
        pl->vcache = cache;
        pl->psram[R_VA] = size[R_VA] < cache ? size[R_VA] : cache;
        pl->psram[R_VB] = pl->psram[R_VA] == size[R_VA] ? (size[R_VB] < cache - size[R_VA] ? size[R_VB] : cache - size[R_VA]) : 0;
        ok = (blk[R_VA] = psramAlloc(cache)) != nullptr && (blk[R_VB] = psramAlloc(tb)) != nullptr;
    }
    else
        for (int r = R_VA; r <= R_VB && ok; r++)
        {
            if (!size[r])
                continue;
            uint32_t n = psramLargest();
            if (n > size[r])
                n = size[r];
            if (r == R_VA && n < 64 * 1024)
                ok = false; // the game needs some
            pl->psram[r] = n;
            if (n)
                blk[r] = psramAlloc(n);
        }
    for (int r = 0; r < R_COUNT; r++)
        psramFree(blk[r]);
    psramFree(spare);
    if (!pl->vcache)
        for (int r = 0; r < R_COUNT; r++)
            pl->missing += size[r] - pl->flash[r] - pl->psram[r];
    if (ok && !pl->missing)
        return true;
    // the graphics paged, when the rest does not fit (or only without some
    // of the samples)
    Plan paged;
    if (planPaged(g, &paged))
    {
        *pl = paged;
        return true;
    }
    return ok;
}

// Bytes from .. from + len - 1 of region r into dst, from the optimized copy
// (the graphics and the fix layer in the drawing's form), with the loading
// bar.
static bool loadRegion(int g, int r, uint8_t *dst, uint32_t from, uint32_t len, uint32_t *done, uint32_t total)
{
    char path[80];
    ngoPath(g, path, sizeof(path));
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    bool ok = fil && f_open(fil, path, FA_READ) == FR_OK && f_lseek(fil, ngoHdr.ofs[r] + from) == FR_OK;
    if (ok)
    {
        const uint32_t size = len, CHUNK = 64 * 1024;
        for (uint32_t at = 0; at < size && ok; at += CHUNK)
        {
            const uint32_t n = size - at < CHUNK ? size - at : CHUNK;
            UINT br = 0;
            ok = f_read(fil, dst + at, n, &br) == FR_OK && br == n;
            *done += n;
            drawLoadBar(*done, total);
            tuh_task();
        }
        f_close(fil);
    }
    Frens::f_free(fil);
    return ok;
}

// ---------------------------------------------------------------------------
// The graphics paged (Plan::ccache, ng_cpager.h): core0 keeps the pager's
// books; the card's reader on core1 reads the pages it is given
// (sdstream_c_post()).
// ---------------------------------------------------------------------------
static bool cpagerOn = false;
static struct
{
    uint32_t holds, holdUs, holdMaxUs, gaveUp, posted, failed, undrawn;
} cpst;

// Lines about the Neo Geo CD's loads and reads (cdNote()): printed at once in
// a normal build; with NG_FPS_LOG they wait for the frame rate's line to be
// out and go the same way, so that the two do not mix
static char cdNotes[640];
static uint32_t cdNotesLen = 0;

// The display's frame starts seen far from those counted on (noteSync()):
// set aside, and taken as the display's frame having moved
static uint32_t syncSetAside = 0, syncMoves = 0;
static int32_t syncSetAsideErr = 0;

static void cdNote(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void cdNote(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
#if NG_FPS_LOG && !NG_FRAME_STATS
    const uint32_t room = sizeof(cdNotes) - cdNotesLen;
    const int n = room > 1 ? vsnprintf(cdNotes + cdNotesLen, room, fmt, ap) : 0;
    if (n > 0)
        cdNotesLen += (uint32_t)n < room ? (uint32_t)n : room - 1;
#else
    vprintf(fmt, ap);
#endif
    va_end(ap);
}

#if NG_FPS_LOG && !NG_FRAME_STATS
// The frame rate's line (NG_FPS_LOG): counted per frame, printed every 300
// frames from a line in PSRAM a few characters a frame (the UART's FIFO).
static uint32_t frameCount = 0;
static struct
{
    uint32_t frames, drawn, late, dropped, workSum, workMax, undrawn0, holds0, holdUs0, underruns0;
} fpsl;
static char *fplLine;
static uint32_t fplAt, fplLen;
static char *fplWait;      // the next line, made while another goes out (sent before cdNote()'s)
static uint32_t fplWaitLen;
// the display frame starts counted on against those seen (noteSync()): the
// largest gap in frames, and the error now and with 16683 us a frame (as
// before); the rows drawn past their deadline (the row hooks)
static uint32_t syncAgeMax = 0, syncErrMax = 0, syncErrOldMax = 0;
static volatile uint32_t tornRowsLog = 0;
static uint32_t displayFrameNs();
#if !NG_FRAME_STATS
// The HDMI queue's dry moments: core1 notes them (hdmiTopUp()), with the
// time since its top-up before, the frames posted and not made yet, made
// and not pushed, and the time since core0's last post; core0 prints them
// with its last frames' times (fpsWork).
struct DryNote
{
    uint32_t frame, gap, backlog, ready, sincePost;
};
static DryNote dryNote[8];
static volatile uint32_t dryNotes = 0;
static volatile uint32_t dryBacklog = 0, dryReady = 0, drySincePost = 0; // set before core1's top-up
static uint32_t fpsWork[8];                                               // by frameCount % 8
#endif
static void fpsLogFrame(uint32_t work, bool drawn)
{
    fpsl.frames++;
    fpsl.drawn += drawn;
    fpsl.workSum += work;
    if (work > fpsl.workMax)
        fpsl.workMax = work;
#if !NG_FRAME_STATS
    fpsWork[frameCount % 8] = work;
    {
        static uint32_t shown = 0;
        if (dryNotes - shown > 8)
            shown = dryNotes - 8;
        while (shown != dryNotes)
        {
            const DryNote d = dryNote[shown % 8];
            shown++;
            cdNote("hdmi dry at frame %lu: %lu us since the top-up before, %lu posted not made, %lu made not pushed, "
                   "%lu us since a post; core0 us %lu %lu %lu %lu %lu (frame %lu last)\n",
                   (unsigned long)d.frame, (unsigned long)d.gap, (unsigned long)d.backlog, (unsigned long)d.ready,
                   (unsigned long)d.sincePost, (unsigned long)fpsWork[(frameCount - 4) % 8],
                   (unsigned long)fpsWork[(frameCount - 3) % 8], (unsigned long)fpsWork[(frameCount - 2) % 8],
                   (unsigned long)fpsWork[(frameCount - 1) % 8], (unsigned long)fpsWork[frameCount % 8],
                   (unsigned long)frameCount);
        }
    }
#endif
    frameCount++;
    if (!fplLine)
        fplLine = (char *)Frens::f_malloc(320);
    if (!fplWait)
        fplWait = (char *)Frens::f_malloc(320);
    if (fpsl.frames == 300)
    {
        const uint32_t u = hstx_di_queue_get_underrun_count();
        if (fplLine && fplWait)
        {
            const uint32_t torn = tornRowsLog;
            static uint32_t tornLast = 0;
            const int n = snprintf(fplWait, 320,
                                   "fps: frame %lu, drawn %lu of 300, late %lu, dropped %lu, core0 us avg %lu max %lu, holds %lu (%lu ms, longest %lu ms), undrawn %lu, underruns %lu; torn rows %lu; starts seen at most %lu frames apart, off by %lu us (%lu with 16683 us), frame %lu ns\r\n",
                                   (unsigned long)frameCount, (unsigned long)fpsl.drawn, (unsigned long)fpsl.late,
                                   (unsigned long)fpsl.dropped, (unsigned long)(fpsl.workSum / 300),
                                   (unsigned long)fpsl.workMax, (unsigned long)(cpst.holds - fpsl.holds0),
                                   (unsigned long)((cpst.holdUs - fpsl.holdUs0) / 1000),
                                   (unsigned long)(cpst.holdMaxUs / 1000), (unsigned long)(cpst.undrawn - fpsl.undrawn0), (unsigned long)(u - fpsl.underruns0),
                                   (unsigned long)(torn - tornLast), (unsigned long)syncAgeMax, (unsigned long)syncErrMax,
                                   (unsigned long)syncErrOldMax, (unsigned long)displayFrameNs());
            tornLast = torn;
            cpst.holdMaxUs = 0; // (the longest hold of each line's 300 frames)
            syncAgeMax = syncErrMax = syncErrOldMax = 0;
            fplWaitLen = n < 0 ? 0 : n > 319 ? 319 : (uint32_t)n;
        }
        {
            static uint32_t asideLast = 0, movesLast = 0;
            if (syncSetAside != asideLast || syncMoves != movesLast)
                cdNote("display: %lu frame starts set aside (last %ld us off), %lu times moved\n",
                       (unsigned long)(syncSetAside - asideLast), (long)syncSetAsideErr,
                       (unsigned long)(syncMoves - movesLast));
            asideLast = syncSetAside;
            movesLast = syncMoves;
        }
        fpsl = {};
        fpsl.holds0 = cpst.holds;
        fpsl.holdUs0 = cpst.holdUs;
        fpsl.undrawn0 = cpst.undrawn;
        fpsl.underruns0 = u;
    }
    if (fplLine && fplAt == fplLen && fplWaitLen)
    {
        memcpy(fplLine, fplWait, fplWaitLen);
        fplLen = fplWaitLen;
        fplAt = 0;
        fplWaitLen = 0;
    }
    if (fplLine && fplAt == fplLen && cdNotesLen)
    {
        // the CD's next line (cdNote())
        uint32_t n = 0;
        while (n < cdNotesLen && n < 317 && cdNotes[n] != '\n')
            n++;
        memcpy(fplLine, cdNotes, n);
        const uint32_t used = n < cdNotesLen ? n + 1 : n;
        memmove(cdNotes, cdNotes + used, cdNotesLen - used);
        cdNotesLen -= used;
        fplLine[n] = '\r';
        fplLine[n + 1] = '\n';
        fplLen = n + 2;
        fplAt = 0;
    }
#if defined(PICO_DEFAULT_UART)
    uart_inst_t *const uu = uart_get_instance(PICO_DEFAULT_UART);
    while (fplAt < fplLen && uart_is_writable(uu))
        uart_get_hw(uu)->dr = (uint8_t)fplLine[fplAt++];
#endif
}
#endif

// the pages read handed to the pager, and pages to read given to the reader
static void __not_in_flash_func(cpagerService)()
{
    uint32_t page;
    int ok;
    bool any = false;
    while (sdstream_c_done(&page, &ok))
    {
        if (ok)
            ng_cpager_filled(page);
        else
        {
            ng_cpager_failed(page);
            cpst.failed++;
        }
        any = true;
    }
    (void)any;
    uint8_t *dst;
    uint32_t ofs, len;
    while (sdstream_c_pending() < NG_CPAGER_INFLIGHT && ng_cpager_take(&page, &dst, &ofs, &len))
    {
        len = (len + 511) & ~511u; // the copy's last page: its padding read too
        if (sdstream_c_post(page, dst, ofs, len))
            cpst.posted++;
        else
        {
            ng_cpager_failed(page);
            cpst.failed++;
        }
    }
}

// The picture's first line, a page it shows not here: the machine waits for
// it (the last picture stays on the screen). Given up when the card does not
// read, or when nothing is read and nothing can be: every slot of the cache
// holds a page of this picture or the last (the MVS BIOS's memory check
// shows sprites of every tile); its pages pop in.
#define CPAGER_GIVE_UP_US 500000u
static volatile bool cpHolding = false; // core1 makes the sound it has meanwhile (soundTask())
static void afterHold();
static void __not_in_flash_func(cpagerHold)()
{
    const uint32_t t0 = time_us_32();
    cpHolding = true;
    uint32_t progress = t0, posted = cpst.posted, pending = sdstream_c_pending();
    while (ng_cpager_urgent())
    {
        cpagerService();
        sdstream_assist();
        const uint32_t now = time_us_32();
        if (cpst.posted != posted || sdstream_c_pending() != pending)
        {
            posted = cpst.posted;
            pending = sdstream_c_pending();
            progress = now;
        }
        if (!sdstream_active() || now - progress > CPAGER_GIVE_UP_US || !sdstream_c_pending())
        {
            ng_cpager_unhold();
            cpst.gaveUp++;
            break;
        }
    }
    cpHolding = false;
    afterHold();
    const uint32_t us = time_us_32() - t0;
    cpst.holds++;
    cpst.holdUs += us;
    if (us > cpst.holdMaxUs)
        cpst.holdMaxUs = us;
}

// ---------------------------------------------------------------------------
// The Neo Geo CD (neogeo/ng_cd.c): a disc is a .cue sheet with its tracks
// (ngcd_disc.c), in CDROOT or in a folder of its own there, listed with the
// cartridges (scanDiscs()). Its BIOS - the UniBIOS CD, else the CDZ's, the
// top or the front loader's - is copied into flash once, at the top of the
// games' room: a cartridge's copy that reaches it writes over it, and it is
// copied again (its CRC tells). The machine's RAM (7.3 MB: the program, the
// sprites' graphics, the samples, the Z80's, the fix layer's, the drive's
// buffer) is in PSRAM. The sectors are read through FatFs on core0 as the
// drive reads them; the CD audio goes with each frame's YM2610 log to core1,
// which mixes it into that frame's sound (ng_cd_mix()).
// ---------------------------------------------------------------------------
#define CDROOT "/roms/neogeocd"
#define MAX_DISCS 64
#ifndef NG_CD_LOAD_SPEED
#define NG_CD_LOAD_SPEED 1 // the CDZ's and the UniBIOS's loads this many times as fast (ng_cd_set_load_speed())
#endif
static char *discPath[MAX_DISCS]; // the discs' .cue sheets, in PSRAM
static int ndiscs = 0;

// FNV-1a, case ignored
static uint32_t fnvCase(const char *s)
{
    uint32_t h = 2166136261u;
    for (; *s; s++)
        h = (h ^ (uint8_t)tolower((unsigned char)*s)) * 16777619u;
    return h;
}

static bool isCue(const char *name)
{
    const size_t n = strlen(name);
    return n >= 5 && strcasecmp(name + n - 4, ".cue") == 0;
}

// a disc into the list: its title the folder's name, or the sheet's
static void addDisc(const char *path, const char *title, int titleLen)
{
    if (ngames >= MAX_GAMES || ndiscs >= MAX_DISCS)
        return;
    char *p = (char *)psramAlloc((uint32_t)strlen(path) + 1);
    if (!p)
        return;
    strcpy(p, path);
    Game &g = games[ngames];
    memset(&g, 0, sizeof(g));
    g.id = -1;
    g.pic = -1;
    g.cd = true;
    g.disc = (uint8_t)ndiscs;
    // its name in LASTSET.TXT and for a start after a restart
    snprintf(g.folder, sizeof(g.folder), "cd%08lx", (unsigned long)fnvCase(path));
    snprintf(g.title, sizeof(g.title), "%.*s", titleLen, title);
    snprintf(g.sub, sizeof(g.sub), "Neo Geo CD");
    discPath[ndiscs++] = p;
    ngames++;
}

// The discs in CDROOT, after the cartridges' scan: a .cue sheet there, or
// the first one in each of its folders; then the whole list sorted by title.
static void scanDiscs()
{
    if (!games)
        return;
    const uint64_t t0 = Frens::time_us();
    DIR *d = (DIR *)Frens::f_malloc(sizeof(DIR));
    DIR *sub = (DIR *)Frens::f_malloc(sizeof(DIR));
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    FILINFO *f2 = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    const uint32_t pathMax = 2 * (FF_MAX_LFN + 1) + sizeof(CDROOT) + 2;
    char *path = (char *)Frens::f_malloc(pathMax);
    const int first = ngames;
    if (d && sub && fno && f2 && path && f_opendir(d, CDROOT) == FR_OK)
    {
        while (f_readdir(d, fno) == FR_OK && fno->fname[0])
        {
            if (fno->fname[0] == '.' || (fno->fattrib & (AM_HID | AM_SYS)))
                continue;
            if (fno->fattrib & AM_DIR)
            {
                snprintf(path, pathMax, CDROOT "/%s", fno->fname);
                bool found = false;
                if (f_opendir(sub, path) == FR_OK)
                {
                    while (!found && f_readdir(sub, f2) == FR_OK && f2->fname[0])
                        if (!(f2->fattrib & AM_DIR) && isCue(f2->fname))
                        {
                            snprintf(path, pathMax, CDROOT "/%s/%s", fno->fname, f2->fname);
                            found = true;
                        }
                    f_closedir(sub);
                }
                if (found)
                    addDisc(path, fno->fname, (int)strlen(fno->fname));
            }
            else if (isCue(fno->fname))
            {
                snprintf(path, pathMax, CDROOT "/%s", fno->fname);
                addDisc(path, fno->fname, (int)strlen(fno->fname) - 4);
            }
        }
        f_closedir(d);
    }
    Frens::f_free(path);
    Frens::f_free(f2);
    Frens::f_free(fno);
    Frens::f_free(sub);
    Frens::f_free(d);
    if (ngames > first)
    {
        Game &t = games[MAX_GAMES];
        for (int i = 1; i < ngames; i++)
            for (int j = i; j > 0 && strcasecmp(gameTitle(j - 1), gameTitle(j)) > 0; j--)
            {
                t = games[j];
                games[j] = games[j - 1];
                games[j - 1] = t;
            }
    }
    printf("%d Neo Geo CD discs in " CDROOT " (%lu ms)\n", ngames - first,
           (unsigned long)((Frens::time_us() - t0) / 1000));
    setSystemRows();
    for (int i = 0; i < ngames; i++)
        if (games[i].cd)
            printf("  %s  %s\n", games[i].folder, discPath[games[i].disc]);
}

// The disc's .cue sheet's name without ".cue": what its save and its
// carousel picture are called (the names RetroArch gives a disc's save, and
// Redump's discs have)
static void discSheet(int g, char *out, size_t n)
{
    const char *p = discPath[games[g].disc];
    const char *slash = strrchr(p, '/');
    const char *name = slash ? slash + 1 : p;
    const size_t len = strlen(name);
    snprintf(out, n, "%.*s", (int)(isCue(name) ? len - 4 : len), name);
}

// ---------------------------------------------------------------------------
// The Neo Geo CD's backup RAM, its saves: one per disc,
// /SAVES/NEOCD/<sheet>.SRM, its 8 KB a byte an address as Geolith keeps it
// (RetroArch's save for Geolith's core is the same file). A new one is the
// core's (ng_cd_bram_new()); the BIOS formats it when a game first saves.
// Saved as the memory card is: a second after the game last changed it, and
// when the settings menu opens or another game starts; written over the
// file that is there, so the FAT does not change while the game runs. The
// UniBIOS CD keeps its settings at its start ("V2", byte 3 the region in
// the high nibble): the region row's is written there when the disc starts,
// and a region changed in the UniBIOS's own menu becomes the row's.
// ---------------------------------------------------------------------------
#define CDSAVEDIR GAMESAVEDIR "/NEOCD"
#define BRAM_PATH_MAX (sizeof(CDSAVEDIR) + FF_MAX_LFN + 8)
static int bramGame = -1; // the disc whose backup RAM cdm.bram holds
static bool bramDirty;    // changed since it was saved
static int bramQuiet;     // frames since the game last changed it

static bool uniBramRead(int *region, bool *arcade)
{
    const uint8_t *b = cdm.bram;
    if (!b || b[0] != 'V' || b[1] != '2' || (b[3] >> 4) > 2)
        return false;
    *region = b[3] >> 4;
    *arcade = uniSetArcade; // (no arcade mode on the CD: as it was started)
    return true;
}

static void bramSave()
{
    if (bramGame < 0 || !cdm.bram)
        return;
    if (ng_memcard_written())
        bramDirty = true;
    if (!bramDirty || !sdOk)
        return;
    bramDirty = false; // a file that cannot be written: not tried every frame
    const uint64_t t0 = Frens::time_us();
    char *path = (char *)Frens::f_malloc(BRAM_PATH_MAX);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    bool ok = path && fil;
    if (ok)
    {
        char *name = path + sizeof(CDSAVEDIR); // (the name first, then the path around it)
        discSheet(bramGame, name, BRAM_PATH_MAX - sizeof(CDSAVEDIR));
        memcpy(path, CDSAVEDIR "/", sizeof(CDSAVEDIR));
        snprintf(name + strlen(name), BRAM_PATH_MAX - sizeof(CDSAVEDIR) - strlen(name), ".SRM");
        f_mkdir(GAMESAVEDIR);
        f_mkdir(CDSAVEDIR);
        UINT bw = 0;
        ok = f_open(fil, path, FA_WRITE | FA_OPEN_ALWAYS) == FR_OK;
        if (ok)
        {
            ok = f_write(fil, cdm.bram, NG_CD_BRAM_BYTES, &bw) == FR_OK && bw == NG_CD_BRAM_BYTES;
            if (ok && f_size(fil) > NG_CD_BRAM_BYTES)
                ok = f_truncate(fil) == FR_OK;
            ok = f_close(fil) == FR_OK && ok;
        }
        printf("Backup RAM %s %s (%lu ms)\n", ok ? "saved to" : "NOT saved to", path,
               (unsigned long)((Frens::time_us() - t0) / 1000));
    }
    Frens::f_free(fil);
    Frens::f_free(path);
    uniFollow(true);
}

// a frame of the disc's: its backup RAM saved a second after its last change
static void bramTick()
{
    if (bramGame < 0)
        return;
    if (ng_memcard_written())
    {
        bramDirty = true;
        bramQuiet = 0;
    }
    else if (bramDirty && ++bramQuiet >= MEMCARD_QUIET_FRAMES)
        bramSave();
}

// disc g's backup RAM into cdm.bram, before its machine starts: its save,
// else a new one; the UniBIOS's region then the row's
static void bramLoad(int g, int kind)
{
    bramGame = -1;
    bramDirty = false;
    bramQuiet = 0;
    char *path = (char *)Frens::f_malloc(BRAM_PATH_MAX);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    bool loaded = false;
    if (path && fil)
    {
        char *name = path + sizeof(CDSAVEDIR);
        discSheet(g, name, BRAM_PATH_MAX - sizeof(CDSAVEDIR));
        memcpy(path, CDSAVEDIR "/", sizeof(CDSAVEDIR));
        snprintf(name + strlen(name), BRAM_PATH_MAX - sizeof(CDSAVEDIR) - strlen(name), ".SRM");
        if (f_open(fil, path, FA_READ) == FR_OK)
        {
            UINT br = 0;
            loaded = f_size(fil) == NG_CD_BRAM_BYTES && f_read(fil, cdm.bram, NG_CD_BRAM_BYTES, &br) == FR_OK &&
                     br == NG_CD_BRAM_BYTES;
            f_close(fil);
            printf("  backup RAM: %s%s\n", path, loaded ? "" : " is not 8 KB; a new one instead");
        }
        else
            printf("  backup RAM: new (%s from its first save)\n", path);
    }
    Frens::f_free(fil);
    Frens::f_free(path);
    if (!loaded)
        ng_cd_bram_new(cdm.bram, kind, cdm.region);
    uniSetRegion = -1;
    int r;
    bool a;
    if (kind == NG_CD_BIOS_UNI && uniBramRead(&r, &a))
    {
        cdm.bram[3] = (uint8_t)((uniRegion << 4) | (cdm.bram[3] & 0x0f));
        uniSetRegion = uniRegion;
        uniSetArcade = arcadeMode;
    }
    bramGame = g;
}

// --- The rows of the settings menu --------------------------------------------
// The cartridges': region, mode (and with the MVS the test button). A
// disc's: the region, which its machine and the UniBIOS CD take at its start
// as the cartridges' UniBIOS does. With discs on the card the discs' BIOS
// as well; changed while a disc runs, it starts again with that BIOS.
static int cdBiosGet()
{
    return cdBiosChoice;
}
static void cdBiosSet(int choice)
{
    if (choice != cdBiosChoice)
    {
        cdBiosChoice = choice;
        cfgChanged = true;
        if (cdOn)
            systemChanged = true;
    }
}
#define ROW_CD_BIOS {"CD BIOS", "BIOS for discs (/bios). Restarts disc", CD_BIOS_CHOICES, cdBiosChoiceNames, 0, cdBiosGet, cdBiosSet}
// (in flash: the menu reads them where they are; the CD BIOS row last, left
// out without discs)
static const MenuEmulatorOption aesRows[] = {ROW_REGION, ROW_MODE, ROW_CD_BIOS};
static const MenuEmulatorOption mvsRows[] = {ROW_REGION, ROW_MODE, ROW_TEST, ROW_CD_BIOS};
static const MenuEmulatorOption discRows[] = {
    {"Region", "The console's region. Restarts the disc", 3, regionNames, 0, regionGet, regionSet}, ROW_CD_BIOS};

static void setSystemRows()
{
    const int cd = ndiscs > 0;
    if (cdOn)
        menuSetEmulatorOptions(discRows, 2);
    else if (mvsLoaded)
        menuSetEmulatorOptions(mvsRows, 3 + cd);
    else
        menuSetEmulatorOptions(aesRows, 2 + cd);
}

// --- The BIOS, in flash -----------------------------------------------------
#define CD_BIOS_MAGIC 0x4243474eu // "NGCB"
#define CD_BIOS_SPAN 0x90000u     // its header's sector and the 512 KB, to 64 KB

struct CdBiosHeader
{
    uint32_t magic, size, stamp, crc; // the file's size and date, the BIOS's CRC
    char path[96];                    // the file (and the zip's member)
};

// a place for it to be looked for: a file, or a zip's member
struct CdBiosName
{
    const char *file, *member;
};
// (cdBiosKinds: each one's CD_BIOS_ choice)
static const CdBiosName cdBiosNames[] = {
    {"uni-bioscd.rom", nullptr},
    {"uni-bioscd*.zip", "uni-bioscd.rom"}, // the UniBIOS's own zip (uni-bioscd-33.zip)
    {"neocd.bin", nullptr},                // the CDZ's
    {"neocdz.zip", "neocd.bin"},           // MAME's
    {"top-sp1.bin", nullptr},
    {"front-sp1.bin", nullptr},
    {"neocd.zip", "top-sp1.bin"}, // MAME's front and top loaders
    {"neocd.zip", "front-sp1.bin"},
};
static const uint8_t cdBiosKinds[] = {CD_BIOS_UNI, CD_BIOS_UNI, CD_BIOS_CDZ, CD_BIOS_CDZ,
                                      CD_BIOS_TOP, CD_BIOS_FRONT, CD_BIOS_TOP, CD_BIOS_FRONT};
static_assert(sizeof(cdBiosKinds) == sizeof(cdBiosNames) / sizeof(cdBiosNames[0]), "a kind each");

struct CdBiosFile
{
    char path[80];
    const char *member;
    uint32_t size, stamp;
};

static const uint16_t *cdBios = nullptr; // the BIOS in flash, for the disc being started

static uintptr_t cdBiosBase()
{
    if (!flashBase)
        return 0;
    const uintptr_t end = (flashBase + FLASH_PART_HEADER + flashRoom) & ~(uintptr_t)0xffff;
    return end >= flashBase + CD_BIOS_SPAN ? end - CD_BIOS_SPAN : 0;
}

static void cdBiosKey(const CdBiosFile *b, char *key, size_t n)
{
    snprintf(key, n, "%s%s%s", b->path, b->member ? ":" : "", b->member ? b->member : "");
}

// the k-th of cdBiosNames in dir, when it is there
static bool cdBiosFind(const char *dir, int k, CdBiosFile *b, DIR *d, FILINFO *fno)
{
    const CdBiosName &c = cdBiosNames[k];
    const char *star = strchr(c.file, '*');
    bool found = false;
    if (star)
    {
        const size_t pre = (size_t)(star - c.file), sufLen = strlen(star + 1);
        if (f_opendir(d, dir) == FR_OK)
        {
            while (!found && f_readdir(d, fno) == FR_OK && fno->fname[0])
            {
                const size_t n = strlen(fno->fname);
                found = !(fno->fattrib & AM_DIR) && n >= pre + sufLen && strncasecmp(fno->fname, c.file, pre) == 0 &&
                        strcasecmp(fno->fname + n - sufLen, star + 1) == 0;
            }
            f_closedir(d);
        }
        if (found)
            snprintf(b->path, sizeof(b->path), "%s/%s", dir, fno->fname);
    }
    else
    {
        snprintf(b->path, sizeof(b->path), "%s/%s", dir, c.file);
        found = f_stat(b->path, fno) == FR_OK && !(fno->fattrib & AM_DIR);
    }
    if (!found)
        return false;
    b->member = c.member;
    b->size = (uint32_t)fno->fsize;
    b->stamp = ((uint32_t)fno->fdate << 16) | fno->ftime;
    return b->member || b->size == NG_CD_BIOS_BYTES;
}

static bool cdBiosInFlash(const CdBiosFile *b)
{
    const uintptr_t base = cdBiosBase();
    if (!base)
        return false;
    const CdBiosHeader *h = (const CdBiosHeader *)base;
    char key[sizeof(h->path)];
    cdBiosKey(b, key, sizeof(key));
    if (h->magic != CD_BIOS_MAGIC || h->size != b->size || h->stamp != b->stamp ||
        strncmp(h->path, key, sizeof(h->path)) != 0)
        return false;
    const uint8_t *data = (const uint8_t *)(base + FLASH_PART_HEADER);
    return (uint32_t)mz_crc32(MZ_CRC32_INIT, data, NG_CD_BIOS_BYTES) == h->crc &&
           ng_cd_bios_kind((const uint16_t *)data) != NG_CD_BIOS_UNKNOWN;
}

static bool cdBiosRead(const CdBiosFile *b, uint8_t *out, FIL *f)
{
    if (f_open(f, b->path, FA_READ) != FR_OK)
        return false;
    const bool ok = b->member ? zipRead(f, b->member, out, NG_CD_BIOS_BYTES, NG_CD_BIOS_BYTES)
                              : readFileAt(f, 0, out, NG_CD_BIOS_BYTES);
    f_close(f);
    return ok && ng_cd_bios_kind((const uint16_t *)out) != NG_CD_BIOS_UNKNOWN;
}

// data (PSRAM) into flash, its header last (core1 held); 0 when done
static const char *cdBiosWrite(const CdBiosFile *b, const uint8_t *data, const char *title)
{
    const uintptr_t base = cdBiosBase();
    const uint32_t ofs = (uint32_t)(base - XIP_BASE);
    CdBiosHeader h;
    memset(&h, 0, sizeof(h));
    h.magic = CD_BIOS_MAGIC;
    h.size = b->size;
    h.stamp = b->stamp;
    h.crc = (uint32_t)mz_crc32(MZ_CRC32_INIT, data, NG_CD_BIOS_BYTES);
    cdBiosKey(b, h.path, sizeof(h.path));
    printf("Copying the Neo Geo CD BIOS %s into flash at 0x%08lx\n", h.path, (unsigned long)base);
    Frens::flashProgressBegin("Copying the Neo Geo CD BIOS to flash memory", title);
    uint32_t scratchSize;
    uint8_t *const bounce = (uint8_t *)ng_scratch(&scratchSize);
    for (uint32_t e = 0; e < CD_BIOS_SPAN; e += 0x10000)
    {
        Frens::flashEraseSafe(ofs + e, 0x10000);
        tuh_task();
    }
    for (uint32_t k = 0; k < NG_CD_BIOS_BYTES; k += FLASH_PIECE)
    {
        memcpy(bounce, data + k, FLASH_PIECE);
        Frens::flashProgramSafe(ofs + FLASH_PART_HEADER + k, bounce, FLASH_PIECE);
        tuh_task();
        if (((k + FLASH_PIECE) & 0xffff) == 0)
            Frens::flashProgressUpdate(k + FLASH_PIECE, NG_CD_BIOS_BYTES);
    }
    memset(bounce, 0xff, 256);
    memcpy(bounce, &h, sizeof(h));
    Frens::flashProgramSafe(ofs, bounce, 256);
    xip_cache_invalidate_range(ofs, CD_BIOS_SPAN);
    const bool ok = cdBiosInFlash(b);
    Frens::flashProgressEnd(ok);
    return ok ? nullptr : "Its BIOS could not be copied into flash.";
}

// cdBios set: the first BIOS found, from flash, or copied there first (the
// board then restarts to start game g); else why not
static const char *cdBiosReady(int g)
{
    static const char *const dirs[] = {BIOSDIR, CDROOT};
    cdBios = nullptr;
    FIL *f = (FIL *)Frens::f_malloc(sizeof(FIL));
    DIR *d = (DIR *)Frens::f_malloc(sizeof(DIR));
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    CdBiosFile *b = (CdBiosFile *)Frens::f_malloc(sizeof(CdBiosFile));
    static const char *const missing[CD_BIOS_CHOICES] = {
        "There is no Neo Geo CD BIOS in " BIOSDIR ".", "There is no UniBIOS CD in " BIOSDIR ".",
        "There is no CDZ BIOS in " BIOSDIR ".", "There is no top loader BIOS in " BIOSDIR ".",
        "There is no front loader BIOS in " BIOSDIR "."};
    const char *why = missing[cdBiosChoice];
    bool done = !(f && d && fno && b);
    for (int k = 0; !done && k < (int)(sizeof(cdBiosNames) / sizeof(cdBiosNames[0])) * 2; k++)
    {
        if (cdBiosChoice != CD_BIOS_AUTO &&
            cdBiosKinds[k % (int)(sizeof(cdBiosNames) / sizeof(cdBiosNames[0]))] != cdBiosChoice)
            continue;
        if (!cdBiosFind(dirs[k / (int)(sizeof(cdBiosNames) / sizeof(cdBiosNames[0]))],
                        k % (int)(sizeof(cdBiosNames) / sizeof(cdBiosNames[0])), b, d, fno))
            continue;
        char key[96];
        cdBiosKey(b, key, sizeof(key));
        if (cdBiosInFlash(b))
        {
            cdBios = (const uint16_t *)(cdBiosBase() + FLASH_PART_HEADER);
            printf("CD BIOS: %s, in flash\n", key);
            why = nullptr;
            break;
        }
        if (!cdBiosBase())
        {
            why = "There is no room in flash for its BIOS.";
            break;
        }
        uint8_t *buf = (uint8_t *)psramAlloc(NG_CD_BIOS_BYTES);
        if (!buf)
        {
            why = "It does not fit this board's PSRAM.";
            break;
        }
        if (!cdBiosRead(b, buf, f))
        {
            printf("CD BIOS: %s is not one\n", key);
            psramFree(buf);
            continue;
        }
        why = cdBiosWrite(b, buf, gameTitle(g));
        psramFree(buf);
        if (!why)
            restartToStart(g); // as after a game's copy (see restartToStart())
        done = true;
    }
    Frens::f_free(b);
    Frens::f_free(fno);
    Frens::f_free(d);
    Frens::f_free(f);
    return why;
}

// --- The disc, through FatFs --------------------------------------------------
// Each file read NG_CD_READ_AHEAD bytes at a time from a 512-byte boundary:
// one command to the card for several of the drive's sectors (each read of
// one cost ~1.8 ms, most of it the card's answer and FatFs's partial
// sectors), the next ones then copied from PSRAM. 0: each sector read as
// asked, straight into the drive's buffer. 4 KB (2.3 ms on the Fruit Jam)
// and not more: a read lands in whichever frame the drive needs it, and
// 8 KB (4.4 ms) took KOF '98's heaviest frames (~13 ms) past the display's.
#ifndef NG_CD_READ_AHEAD
#define NG_CD_READ_AHEAD 4096
#endif
static_assert(NG_CD_READ_AHEAD % 512 == 0, "whole sectors of the card");
static struct
{
    uint32_t n, blocks, us, max; // requests, blocks read from the card, their time, the longest (since the last stats line)
} cdReads;

// The disc's files mapped on the card. A FAT32 seek follows the file's
// chain of clusters, from its start when it goes back (single reads of
// 13-16 ms on the Fruit Jam in KOF '98's loads), and opening a track's file
// searched its folder (KOF '98's: 40 long names). Each file is mapped the
// first time the disc opens it (ngcd_disc_open() looks at all of them) into
// its runs of clusters, and read by sector with disk_read() from then on,
// without FatFs. One that does not fit the tables is read through FatFs.
#define CD_MAP_FILES 128
#define CD_MAP_RUNS 2048
#define CD_MAP_PATHS 16384
struct CdRun
{
    uint32_t clu, n; // its first cluster, counted in the file, and how many
    LBA_t sector;    // the first one's on the card
};
struct CdMap
{
    uint32_t path;      // in cdMap.paths
    uint32_t run, runs; // in cdMap.run
    uint64_t size;
};
static struct
{
    CdMap *map;  // CD_MAP_FILES of them (PSRAM)
    CdRun *run;  // CD_MAP_RUNS
    char *paths; // CD_MAP_PATHS bytes
    uint32_t maps, runs, pathsUsed;
    FATFS *fs;                  // the card's: where its clusters are
    uint32_t us, checks, diffs; // the time the maps took; reads compared with FatFs's (NG_FPS_LOG)
} cdMap;

static void cdMapFree()
{
    psramFree(cdMap.map);
    psramFree(cdMap.run);
    psramFree(cdMap.paths);
    memset(&cdMap, 0, sizeof(cdMap));
}

static const CdMap *cdMapFind(const char *path)
{
    for (uint32_t i = 0; i < cdMap.maps; i++)
        if (!strcmp(&cdMap.paths[cdMap.map[i].path], path))
            return &cdMap.map[i];
    return nullptr;
}

// the open file's map, its clusters found with f_lseek() (to a cluster's
// last byte + 1, which leaves FatFs in that cluster without reading it)
static const CdMap *cdMapAdd(const char *path, FIL *fil)
{
    const uint32_t len = (uint32_t)strlen(path) + 1;
    if (!cdMap.map)
    {
        cdMap.map = (CdMap *)psramAlloc(CD_MAP_FILES * sizeof(CdMap));
        cdMap.run = (CdRun *)psramAlloc(CD_MAP_RUNS * sizeof(CdRun));
        cdMap.paths = (char *)psramAlloc(CD_MAP_PATHS);
        if (!cdMap.map || !cdMap.run || !cdMap.paths)
        {
            cdMapFree();
            return nullptr;
        }
    }
    if (cdMap.maps >= CD_MAP_FILES || cdMap.pathsUsed + len > CD_MAP_PATHS)
        return nullptr;
    const uint32_t t0 = time_us_32();
    FATFS *fs = fil->obj.fs;
    const uint32_t bcs = (uint32_t)fs->csize * 512u;
    const uint64_t size = (uint64_t)f_size(fil);
    const uint32_t clusters = (uint32_t)((size + bcs - 1) / bcs);
    const uint32_t first = cdMap.runs;
    uint32_t runs = 0;
    bool ok = true;
    for (uint32_t c = 0; ok && c < clusters; c++)
    {
        const uint64_t to = (uint64_t)(c + 1) * bcs < size ? (uint64_t)(c + 1) * bcs : size;
        if (f_lseek(fil, (FSIZE_t)to) != FR_OK || fil->clust < 2)
        {
            ok = false;
            break;
        }
        const LBA_t sector = fs->database + (LBA_t)fs->csize * (fil->clust - 2);
        CdRun *r = runs ? &cdMap.run[first + runs - 1] : nullptr;
        if (r && r->sector + (LBA_t)r->n * fs->csize == sector)
            r->n++;
        else if (first + runs < CD_MAP_RUNS)
            cdMap.run[first + runs++] = {c, 1, sector};
        else
            ok = false;
    }
    cdMap.us += time_us_32() - t0;
    if (!ok)
        return nullptr;
    CdMap *m = &cdMap.map[cdMap.maps++];
    memcpy(&cdMap.paths[cdMap.pathsUsed], path, len);
    *m = {cdMap.pathsUsed, first, runs, size};
    cdMap.pathsUsed += len;
    cdMap.runs += runs;
    cdMap.fs = fs;
    return m;
}

// up to len bytes of a mapped file from byte `from` (a multiple of 512),
// whole sectors into dst (which holds them): the bytes there are
static UINT cdMapRead(const CdMap *m, uint64_t from, uint8_t *dst, uint32_t len)
{
    if (from >= m->size)
        return 0;
    const uint32_t want = m->size - from < len ? (uint32_t)(m->size - from) : len;
    const uint32_t csize = cdMap.fs->csize, bcs = csize * 512u;
    uint32_t sectors = (want + 511u) / 512u, done = 0;
    uint64_t at = from;
    while (sectors)
    {
        const uint32_t c = (uint32_t)(at / bcs);
        uint32_t lo = m->run, hi = m->run + m->runs; // the run holding cluster c
        while (hi - lo > 1)
        {
            const uint32_t mid = (lo + hi) / 2;
            if (cdMap.run[mid].clu <= c)
                lo = mid;
            else
                hi = mid;
        }
        const CdRun r = cdMap.run[lo];
        if (c < r.clu || c >= r.clu + r.n)
            return 0;
        const uint32_t in = (uint32_t)(at % bcs) / 512u;
        const uint32_t room = (r.clu + r.n - c) * csize - in;
        const uint32_t k = room < sectors ? room : sectors;
        if (disk_read(cdMap.fs->pdrv, dst + done, r.sector + (LBA_t)(c - r.clu) * csize + in, k) != RES_OK)
            return 0;
        done += k * 512u;
        at += (uint64_t)k * 512u;
        sectors -= k;
    }
    return want;
}

#if NG_FPS_LOG
// a measuring build: 8 places of each mapped file read both ways
static void cdMapCheck(const CdMap *m, FIL *fil)
{
    uint8_t *a = (uint8_t *)psramAlloc(2 * NG_CD_READ_AHEAD), *b = a + NG_CD_READ_AHEAD;
    if (!a)
        return;
    for (int k = 0; k < 8 && m->size; k++)
    {
        const uint64_t at = (m->size - 1) * (uint64_t)k / 7u & ~(uint64_t)511;
        UINT br = 0;
        const UINT n = cdMapRead(m, at, a, NG_CD_READ_AHEAD);
        const bool ok = f_lseek(fil, (FSIZE_t)at) == FR_OK && f_read(fil, b, NG_CD_READ_AHEAD, &br) == FR_OK;
        cdMap.checks++;
        if (!ok || n != br || memcmp(a, b, n))
            cdMap.diffs++;
    }
    psramFree(a);
}
#endif

struct CdFile
{
    FIL fil;           // open when not mapped
    const CdMap *map;  // or this (NG_CD_READ_AHEAD only)
    uint8_t *ra;       // NG_CD_READ_AHEAD bytes of the file (PSRAM)
    uint64_t raOfs;    // from here
    uint32_t raLen;    // 0: none
};

static void *cdOpen(const char *path)
{
    CdFile *f = (CdFile *)Frens::f_malloc(sizeof(CdFile));
    if (!f)
        return nullptr;
    f->ra = NG_CD_READ_AHEAD ? (uint8_t *)psramAlloc(NG_CD_READ_AHEAD) : nullptr;
    f->raLen = 0;
    f->map = nullptr;
    if (f->ra || !NG_CD_READ_AHEAD)
    {
        if (NG_CD_READ_AHEAD && (f->map = cdMapFind(path)) != nullptr)
            return f;
        if (f_open(&f->fil, path, FA_READ) == FR_OK)
        {
            if (NG_CD_READ_AHEAD && (f->map = cdMapAdd(path, &f->fil)) != nullptr)
            {
#if NG_FPS_LOG
                cdMapCheck(f->map, &f->fil);
#endif
                f_close(&f->fil);
            }
            return f;
        }
    }
    psramFree(f->ra);
    Frens::f_free(f);
    return nullptr;
}

static uint64_t cdSize(void *h)
{
    CdFile *f = (CdFile *)h;
    return f->map ? f->map->size : (uint64_t)f_size(&f->fil);
}

static uint32_t cdReadAt(void *h, uint64_t off, void *dst, uint32_t len)
{
    CdFile *f = (CdFile *)h;
    uint8_t *const out = (uint8_t *)dst;
    uint32_t done = 0;
    cdReads.n++;
    if (!NG_CD_READ_AHEAD)
    {
        const uint32_t t0 = time_us_32();
        UINT br = 0;
        const bool there = (uint64_t)f_tell(&f->fil) == off || f_lseek(&f->fil, (FSIZE_t)off) == FR_OK;
        if (!there || f_read(&f->fil, dst, len, &br) != FR_OK)
            br = 0;
        const uint32_t t = time_us_32() - t0;
        cdReads.blocks++;
        cdReads.us += t;
        if (t > cdReads.max)
            cdReads.max = t;
        return br;
    }
    while (done < len)
    {
        const uint64_t at = off + done;
        if (!f->raLen || at < f->raOfs || at >= f->raOfs + f->raLen)
        {
            const uint32_t t0 = time_us_32();
            const uint64_t from = at & ~(uint64_t)511;
            UINT br = 0;
            f->raLen = 0;
            bool ok;
            if (f->map)
                ok = (br = cdMapRead(f->map, from, f->ra, NG_CD_READ_AHEAD)) > 0;
            else
            {
                const bool there = (uint64_t)f_tell(&f->fil) == from || f_lseek(&f->fil, (FSIZE_t)from) == FR_OK;
                ok = there && f_read(&f->fil, f->ra, NG_CD_READ_AHEAD, &br) == FR_OK && br > 0;
            }
            const uint32_t t = time_us_32() - t0;
            cdReads.blocks++;
            cdReads.us += t;
            if (t > cdReads.max)
                cdReads.max = t;
            if (!ok)
                break;
            f->raOfs = from;
            f->raLen = br;
        }
        const uint32_t in = (uint32_t)(at - f->raOfs);
        const uint32_t n = f->raLen - in < len - done ? f->raLen - in : len - done;
        memcpy(out + done, f->ra + in, n);
        done += n;
    }
    return done;
}

static void cdClose(void *h)
{
    CdFile *f = (CdFile *)h;
    if (!f->map)
        f_close(&f->fil);
    psramFree(f->ra);
    Frens::f_free(f);
}

static void *cdAlloc(uint32_t n)
{
    return psramAlloc(n);
}

#if NG_FPS_LOG && !NG_FRAME_STATS
// The card's reads timed by their size (a measuring build, at a disc's
// start): 12 of each from the first track's file, each size elsewhere in it.
static void cdReadBench()
{
    char *path = (char *)Frens::f_malloc(600);
    FIL *fil = (FIL *)Frens::f_malloc(sizeof(FIL));
    uint8_t *buf = (uint8_t *)psramAlloc(32768);
    uint64_t start = 0;
    if (path && fil && buf && ngcd_disc_track_file(1, path, 600, &start) && f_open(fil, path, FA_READ) == FR_OK)
    {
        static const uint32_t sizes[] = {2048, 2352, 4096, 8192, 16384, 32768};
        for (int s = 0; s < 6; s++)
        {
            uint32_t sum = 0, max = 0;
            // 2048: as the drive's data sectors were read (16 bytes into each 2352)
            uint64_t at = start + (uint64_t)(s + 1) * 1048576u + (sizes[s] == 2048 ? 16 : 0);
            for (int k = 0; k < 12; k++)
            {
                const uint32_t t0 = time_us_32();
                UINT br = 0;
                f_lseek(fil, (FSIZE_t)at);
                f_read(fil, buf, sizes[s], &br);
                const uint32_t t = time_us_32() - t0;
                sum += t;
                if (t > max)
                    max = t;
                at += sizes[s] == 2048 ? 2352 : sizes[s];
            }
            cdNote("cd bench: %lu bytes: %lu us avg, %lu max, %lu KB/s\n", (unsigned long)sizes[s],
                   (unsigned long)(sum / 12), (unsigned long)max,
                   (unsigned long)(sum ? (uint64_t)sizes[s] * 12u * 1000000u / 1024u / sum : 0));
        }
        f_close(fil);
    }
    psramFree(buf);
    Frens::f_free(fil);
    Frens::f_free(path);
}
#endif

static const ngcd_io_t cdIo = {cdOpen, cdSize, cdReadAt, cdClose, cdAlloc, psramFree};

// --- The machine ------------------------------------------------------------
// (cdm and cdOn: before the memory card's code)
// a frame's CD audio with its sound slot (postSound(), soundTask()), PSRAM
#define CD_SLOTS 4
static int16_t (*cdSlotAudio)[2 * NG_CD_AUDIO_FRAME_MAX] = nullptr;
static volatile int cdSlotLen[CD_SLOTS];

// the loads, as hosttest/ng_host logs them: a run of frames with data
// sectors read, ended by 60 without
static struct
{
    uint32_t frame;      // the disc's frames run
    bool in;             // a load is going on
    uint32_t first, last, sectors, n;
    uint64_t t0, t1;     // the wall clock at its first and its last frame
    uint32_t audio;      // the frames with CD audio (since the last stats line)
} cdLoad;

static void cdFree()
{
    bramSave();
    bramGame = -1;
    const bool was = cdOn;
    cdOn = false;
    if (was)
        setSystemRows();
    ngcd_disc_close();
    cdMapFree();
    psramFree(cdm.spr);
    psramFree(cdm.prg);
    psramFree(cdm.pcm);
    psramFree(cdm.fix);
    psramFree(cdm.z80);
    psramFree(cdm.sectors);
    psramFree(cdm.audio);
    psramFree(cdm.data);
    psramFree(cdm.bram);
    memset(&cdm, 0, sizeof(cdm));
}

// a frame of the disc's: its loads and the reads' times
static void cdFrameEnd()
{
    const uint32_t d = ngcd_disc_data_sectors();
    const uint64_t now = Frens::time_us();
    const int16_t *s;
    if (ng_cd_audio(&s) > 0)
        cdLoad.audio++;
    if (d)
    {
        if (!cdLoad.in)
        {
            cdLoad.in = true;
            cdLoad.first = cdLoad.frame;
            cdLoad.t0 = now;
            cdLoad.sectors = 0;
        }
        cdLoad.last = cdLoad.frame;
        cdLoad.t1 = now;
        cdLoad.sectors += d;
    }
    else if (cdLoad.in && cdLoad.frame - cdLoad.last >= 60)
    {
        cdLoad.in = false;
        const uint32_t frames = cdLoad.last - cdLoad.first + 1;
        cdNote("cd load %lu: frames %lu-%lu, %lu sectors, %lu ms on the wall clock (%lu frames: %lu ms at 60 Hz)\n",
               (unsigned long)cdLoad.n++, (unsigned long)cdLoad.first, (unsigned long)cdLoad.last,
               (unsigned long)cdLoad.sectors, (unsigned long)((cdLoad.t1 - cdLoad.t0) / 1000), (unsigned long)frames,
               (unsigned long)(frames * 1000u / 60u));
    }
    cdLoad.frame++;
#if NG_FPS_LOG && !NG_FRAME_STATS
    if (cdLoad.frame % 300 == 0)
    {
        cdNote("cd frame %lu: sectors %lu, card reads %lu (%lu us avg, %lu max, %lu ms in all), frames with CD "
               "audio %lu\n",
               (unsigned long)cdLoad.frame, (unsigned long)cdReads.n, (unsigned long)cdReads.blocks,
               (unsigned long)(cdReads.blocks ? cdReads.us / cdReads.blocks : 0), (unsigned long)cdReads.max,
               (unsigned long)(cdReads.us / 1000), (unsigned long)cdLoad.audio);
        cdReads = {};
        cdLoad.audio = 0;
    }
#endif
}

// Starts disc g (startGame()): its BIOS into flash first when it is not
// there (the board restarts then), its RAM in PSRAM, the disc opened.
static void startDisc(int g)
{
    const uint64_t t0 = Frens::time_us();
    waitSound();
    holdCore1(true);
    drawLoadingScreen(g);
    freePsramRegions(); // (the disc before too)
    auto fail = [&](const char *why) {
        printf("%s not started: %s\n", gameTitle(g), why);
        cdFree();
        drawFailedScreen(g, why);
        state = State::Failed;
        holdCore1(false);
    };
    if (const char *why = cdBiosReady(g))
    {
        fail(why);
        return;
    }
    // the AES's memory card and the MVS's backup RAM saved, neither in use
    memcardSave();
    backupSave();
    memcardGame = -1;
    backupGame = -1;
    sdstream_run(0);
    ng_vcache_init(0, 0, nullptr, 0, 0, nullptr);
    vstreamOn = false;
    ng_cpager_init(0, 0, CPAGE_SHIFT, nullptr, 0, nullptr);
    cpagerOn = false;
    cardOn = false;
    // the largest first
    cdm.spr = (uint8_t *)psramAlloc(NG_CD_SPR_BYTES);
    cdm.prg = (uint16_t *)psramAlloc(NG_CD_PRG_BYTES);
    cdm.pcm = (uint8_t *)psramAlloc(NG_CD_PCM_BYTES);
    cdm.fix = (uint8_t *)psramAlloc(NG_CD_FIX_BYTES);
    cdm.z80 = (uint8_t *)psramAlloc(NG_CD_Z80_BYTES);
    cdm.sectors = (uint8_t *)psramAlloc(NG_CD_SECTOR_BUF_BYTES);
    cdm.audio = (int16_t *)psramAlloc(NG_CD_AUDIO_BYTES);
    cdm.data = (uint8_t *)psramAlloc(NG_CD_DATA_BYTES);
    cdm.bram = (uint8_t *)psramAlloc(NG_CD_BRAM_BYTES);
    if (!cdSlotAudio)
        cdSlotAudio = (int16_t(*)[2 * NG_CD_AUDIO_FRAME_MAX])psramAlloc(sizeof(*cdSlotAudio) * CD_SLOTS);
    const uint32_t left = psramLargest();
    if (!cdm.spr || !cdm.prg || !cdm.pcm || !cdm.fix || !cdm.z80 || !cdm.sectors || !cdm.audio || !cdm.data || !cdm.bram ||
        !cdSlotAudio)
    {
        printf("Neo Geo CD: its RAM does not fit PSRAM (%lu KB in one piece left)\n", (unsigned long)(left / 1024));
        fail("It does not fit this board's PSRAM.");
        return;
    }
    printf("Neo Geo CD: its RAM in PSRAM, %lu KB in one piece left\n", (unsigned long)(left / 1024));
    if (!ngcd_disc_open(discPath[games[g].disc], &cdIo))
    {
        fail("Its disc could not be read.");
        return;
    }
    ngcd_disc_print();
    printf("Disc files mapped on the card: %lu of them, %lu runs of clusters, in %lu ms\n", (unsigned long)cdMap.maps,
           (unsigned long)cdMap.runs, (unsigned long)(cdMap.us / 1000));
#if NG_FPS_LOG
    cdNote("cd map: %lu places read both ways, %lu differ\n", (unsigned long)cdMap.checks, (unsigned long)cdMap.diffs);
#endif
#if NG_FPS_LOG && !NG_FRAME_STATS
    cdReadBench();
#endif
    cdm.bios = cdBios;
    cdm.region = uniRegion; // the same codes
    cdm.disc = ngcd_disc();
    const int kind = ng_cd_bios_kind(cdBios);
    bramLoad(g, kind);
    ng_set_backup_ram(nullptr);
    ng_set_dips(0);
    if (!ng_start_cd(&cdm))
    {
        fail("Its machine could not be set up.");
        return;
    }
    ng_cd_set_load_speed(NG_CD_LOAD_SPEED);
    startSpriteFetch();
    startZ80Hot();
    ng_synth_start(cdm.pcm, NG_CD_PCM_BYTES, cdm.pcm, NG_CD_PCM_BYTES, SAMPLERATE);
    memset(&cdLoad, 0, sizeof(cdLoad));
    cdReads = {};
    ngcd_disc_data_sectors(); // (counted from here)
    for (int i = 0; i < CD_SLOTS; i++)
        cdSlotLen[i] = 0;
    cdOn = true;
    setSystemRows();
    holdCore1(false);
    soundStart();
    running = g;
    writeLastGame(g);
    uniPending = false;
    uniPowerCycle = false;
    testHold = 0;
    static const char *const kindName[] = {"unknown", "front loader", "top loader", "CDZ", "UniBIOS CD"};
    printf("Started %s (Neo Geo CD, %s BIOS, region %s, loads x%d, %d KB read ahead) in %lu ms; SRAM heap free %lu KB\n",
           gameTitle(g), kindName[kind], regionWords[cdm.region], NG_CD_LOAD_SPEED, NG_CD_READ_AHEAD / 1024, (unsigned long)((Frens::time_us() - t0) / 1000),
           (unsigned long)(sramHeapFree() / 1024));
    screenClear(SCR_BG);
    state = State::Game;
    paceFrame(true);
}

static void startGame(int g)
{
    if (games[g].cd)
    {
        startDisc(g);
        return;
    }
    const uint64_t t0 = Frens::time_us();
    waitSound(); // core1 is not making sound while the machine is set up
    // nor drawing, nor reading the card: core1 looks at the drawing's state
    // (the video RAM writes logged by the game before, ng_video_work()) and
    // the samples' reader's in its loop, which the set-up below resets
    holdCore1(true);
    drawLoadingScreen(g);
    freePsramRegions();
    const char *gone = recheckGame(g);
    if (const char *why = gone ? gone : ensureNgo(g))
    {
        drawFailedScreen(g, why);
        state = State::Failed;
        holdCore1(false);
        return;
    }

    Plan pl;
    if (!planGame(g, &pl))
    {
        printf("%s: does not fit (%lu KB of flash for the games' data)\n", gameTitle(g),
               (unsigned long)(flashRoom / 1024));
        drawFailedScreen(g, flashBase ? "It is too large for this board yet." : "It does not fit this board's PSRAM.");
        state = State::Failed;
        holdCore1(false);
        return;
    }
    if (pl.missing)
        printf("%s: %lu KB of its samples do not fit this board (they play as silence)\n", gameTitle(g),
               (unsigned long)(pl.missing / 1024));
    sdstream_run(0);
    ng_vcache_init(0, 0, nullptr, 0, 0, nullptr); // off until the samples' cache is set below
    vstreamOn = false;
    ng_cpager_init(0, 0, CPAGE_SHIFT, nullptr, 0, nullptr); // off until the graphics' cache is set below
    cpagerOn = false;
    cardOn = false;
    if (flashBytes(pl.flash))
    {
        if (!flashBase || flashBytes(pl.flash) > flashRoom)
        {
            printf("%s: %lu KB to go into flash, %lu KB there\n", gameTitle(g),
                   (unsigned long)(flashBytes(pl.flash) / 1024), (unsigned long)(flashRoom / 1024));
            drawFailedScreen(g, "It is too large for this board yet.");
            state = State::Failed;
            holdCore1(false);
            return;
        }
        if (!flashPartValid(g, pl.flash))
        {
            if (const char *why = writeFlashPart(g, pl.flash))
            {
                drawFailedScreen(g, why);
                state = State::Failed;
                holdCore1(false);
                return;
            }
            restartToStart(g); // see restartToStart()
        }
    }

    // the regions in PSRAM, read from the card
    const uint8_t *data[R_COUNT] = {}, *dataHi[R_COUNT] = {};
    uint32_t total = 0, done = 0;
    for (int r = 0; r < R_COUNT; r++)
        total += pl.psram[r];
    for (int k = 0; k < R_COUNT; k++)
    {
        const int r = regionOrder[k];
        if (!games[g].size[r])
            continue;
        if (pl.flash[r])
        {
            data[r] = (const uint8_t *)(flashBase + FLASH_PART_HEADER + flashRegionOfs(pl.flash, r));
            printf("  %s: %lu KB from flash\n", regionName[r], (unsigned long)(pl.flash[r] / 1024));
        }
        if (pl.ccache && r == R_C)
        {
            // the graphics' cache: filled from the card as the pictures need it
            psramRegion[R_C] = (uint8_t *)psramAlloc(pl.ccache);
            if (!psramRegion[R_C])
            {
                freePsramRegions();
                drawFailedScreen(g, "It does not fit this board's PSRAM.");
                state = State::Failed;
                holdCore1(false);
                return;
            }
            dataHi[R_C] = psramRegion[R_C];
            printf("  graphics: %lu KB read from the card as needed, through a cache of %lu KB\n",
                   (unsigned long)((games[g].size[R_C] - pl.flash[R_C]) / 1024), (unsigned long)(pl.ccache / 1024));
            continue;
        }
        if (pl.vcache && (r == R_VA || r == R_VB))
        {
            if (r == R_VB)
                continue; // in A's cache
            // the samples' cache, its first blocks A's, then B's
            psramRegion[R_VA] = (uint8_t *)psramAlloc(pl.vcache);
            uint8_t *mem = psramRegion[R_VA];
            if (!mem || !loadRegion(g, R_VA, mem, 0, pl.psram[R_VA], &done, total) ||
                (pl.psram[R_VB] && !loadRegion(g, R_VB, mem + pl.psram[R_VA], 0, pl.psram[R_VB], &done, total)))
            {
                freePsramRegions();
                drawFailedScreen(g, mem ? "Its files could not be read." : "It does not fit this board's PSRAM.");
                state = State::Failed;
                holdCore1(false);
                return;
            }
            data[R_VA] = mem;
            data[R_VB] = pl.psram[R_VB] ? mem + pl.psram[R_VA] : nullptr;
            printf("  samples: %lu KB of %lu KB in a cache of %lu KB\n",
                   (unsigned long)((pl.psram[R_VA] + pl.psram[R_VB]) / 1024),
                   (unsigned long)((games[g].size[R_VA] + games[g].size[R_VB]) / 1024), (unsigned long)(pl.vcache / 1024));
            continue;
        }
        if (!pl.psram[r])
            continue;
        psramRegion[r] = (uint8_t *)psramAlloc(pl.psram[r]);
        if (!psramRegion[r] || !loadRegion(g, r, psramRegion[r], pl.flash[r], pl.psram[r], &done, total))
        {
            freePsramRegions();
            drawFailedScreen(g, psramRegion[r] ? "Its files could not be read." : "It does not fit this board's PSRAM.");
            state = State::Failed;
            holdCore1(false);
            return;
        }
        (pl.flash[r] ? dataHi : data)[r] = psramRegion[r];
        printf("  %s: %lu KB in PSRAM%s\n", regionName[r], (unsigned long)(pl.psram[r] / 1024),
               pl.flash[r] + pl.psram[r] < games[g].size[r] ? " (the rest does not fit)" : "");
    }

    ng_rom_t rom = {};
    rom.bios = (const uint16_t *)bios;
    rom.mvs = mvsLoaded;
    rom.sfix = mvsSfix;
    rom.sm1 = mvsSm1;
    rom.p = (const uint16_t *)data[R_P];
    rom.p_size = games[g].size[R_P];
    rom.m1 = data[R_M1];
    rom.m1_size = games[g].size[R_M1];
    rom.s = data[R_S];
    rom.s_size = games[g].size[R_S];
    rom.c = data[R_C];
    rom.c_size = games[g].size[R_C];
    rom.c_hi = dataHi[R_C];
    rom.c_split = pl.flash[R_C];
    rom.va = data[R_VA];
    rom.va_size = pl.flash[R_VA] + pl.psram[R_VA];
    rom.vb = data[R_VB];
    rom.vb_size = pl.flash[R_VB] + pl.psram[R_VB];
    // the cartridge's protection chip and fix banks (ng_prot.c)
    const int id = games[g].id;
    rom.prot = id >= 0 ? ng_protection(ng_machine_names[ng_games[id].machine]) : NG_PROT_NONE;
    rom.fix_bank = id >= 0 ? ng_fix_banking(ng_machine_names[ng_games[id].machine]) : NG_FIX_BANK_NONE;
    if (rom.prot == NG_PROT_PVC)
        rom.cart_ram = cartRam = (uint16_t *)psramAlloc(NG_CART_RAM_WORDS * sizeof(uint16_t));
    bool streamed = false, paged = false;
    if (pl.ccache)
        cpagerTables = psramAlloc(ng_cpager_table_bytes(games[g].size[R_C], pl.flash[R_C], CPAGE_SHIFT,
                                                        pl.ccache >> CPAGE_SHIFT));
    if (pl.vcache || pl.ccache)
    {
        // the rest read from the card while the game plays, when the card is on
        // the SPI block (not PIO's) and the files' clusters are 4 KB or more
        const uint32_t va = pl.vcache ? games[g].size[R_VA] : 0, vb = pl.vcache ? games[g].size[R_VB] : 0;
        char path[80];
        ngoPath(g, path, sizeof(path));
        if (pl.vcache)
            vcacheTables = psramAlloc(ng_vcache_table_bytes(va, vb, pl.vcache / NG_VBLK));
        const bool open = (!pl.vcache || vcacheTables) && (!pl.ccache || cpagerTables) &&
                          gpio_get_function(SDCARD_PIN_SCK) == GPIO_FUNC_SPI &&
                          sdstream_open(SDCARD_SPI, SDCARD_PIN_CS, path, ngoHdr.ofs[R_VA], va, ngoHdr.ofs[R_VB], vb,
                                        ngoHdr.ofs[R_C], pl.flash[R_C], pl.ccache ? games[g].size[R_C] : 0);
        streamed = open && pl.vcache;
        paged = open && pl.ccache;
        if (pl.ccache && !paged)
        {
            printf("  graphics: they cannot be read from the card while it plays\n");
            freePsramRegions();
            drawFailedScreen(g, "It cannot be read from this card while it plays.");
            state = State::Failed;
            holdCore1(false);
            return;
        }
        if (paged)
        {
            ng_cpager_init(games[g].size[R_C], pl.flash[R_C], CPAGE_SHIFT, psramRegion[R_C],
                           pl.ccache >> CPAGE_SHIFT, cpagerTables);
            ng_cpager_set_hold(cpagerHold);
            memset(&cpst, 0, sizeof(cpst));
            xip_cache_clean_all(); // the cache's pages are written past the XIP cache from now on
            printf("  graphics: paged in 2 KB pages (%lu runs on the card)\n", (unsigned long)sdstream_stats()->runs);
        }
        if (streamed)
        {
            ng_vcache_init(va, vb, psramRegion[R_VA], pl.vcache / NG_VBLK,
                           (pl.psram[R_VA] + pl.psram[R_VB]) / NG_VBLK, vcacheTables);
            xip_cache_clean_all(); // the cache's blocks are written past the XIP cache from now on
            rom.va_size = va;
            rom.vb_size = vb;
            printf("  samples: the rest read from the card as they are played (%lu runs on the card from sector "
                   "%lu, %s addressed)\n",
                   (unsigned long)sdstream_stats()->runs, (unsigned long)sdstream_stats()->first_sector,
                   sdstream_stats()->ccs ? "sector" : "byte");
        }
        else if (pl.vcache)
            printf("  samples: they cannot be read while it plays; the rest plays as silence\n");
    }
    // the MVS's: its backup RAM (the game's, read below), the DIP switches
    // all off, the calendar from where it was
    ng_set_backup_ram(mvsLoaded ? backupRam : nullptr);
    ng_set_dips(0);
    ng_rtc_set_time(mvsClock[0], mvsClock[1], mvsClock[2], mvsClock[3], mvsClock[4], mvsClock[5], mvsClock[6]);
    if (!ng_start(&rom))
    {
        freePsramRegions();
        drawFailedScreen(g, "Its files do not make a cartridge.");
        state = State::Failed;
        holdCore1(false);
        return;
    }
    startSpriteFetch();
    startZ80Hot();
    if (streamed)
        ng_synth_start(nullptr, rom.va_size, nullptr, games[g].size[R_VB], SAMPLERATE);
    else
        ng_synth_start(rom.va, rom.va_size, rom.vb, rom.vb_size, SAMPLERATE);
    holdCore1(false);
    soundStart();
    vstreamOn = streamed; // core1 idle (soundStart()): it looks at the logs from the next frame on
    cpagerOn = paged;
    cardOn = streamed || paged;
    running = g;
    writeLastGame(g); // FatFs's writes before the card is the reader's
    memcardLoad(g);
    backupLoad(g);
    uniApply();
    testHold = 0;
    sdstream_run(cardOn);
    printf("Started %s (%s) in %lu ms; SRAM heap free %lu KB\n", gameTitle(g), gameSet(g),
           (unsigned long)((Frens::time_us() - t0) / 1000), (unsigned long)(sramHeapFree() / 1024));
    screenClear(SCR_BG); // the borders above and below the picture
    state = State::Game;
    paceFrame(true);
}

// ---------------------------------------------------------------------------
// The list of games
// ---------------------------------------------------------------------------
// pico_shared's game carousel: a picture of each game (its title screen,
// 128x96) with the title beside it. The pictures are the card's artwork,
// where pico_shared's emulators keep theirs (menu.cpp, ARTWORKFILE): a file
// a game, /metadata/neogeo/images/128/<c>/<set>.555, which
// tools/mkpictures.py makes from your own ROMs; a Neo Geo CD disc's
// /metadata/neogeocd/images/128/<c>/<cue sheet's name>.555 (a folder of its
// own: ngoTool v0.1.2 takes only names of letters, digits and _ - . in
// /metadata/neogeo). A few at a time are kept in PSRAM, read a piece a frame
// as the carousel asks for them. A game without a file shows the placeholder
// (neogeo/ng_placeholder.h); without either folder there are no pictures at
// all.
// ---------------------------------------------------------------------------
#define PICTURES_DIR "/metadata/neogeo/images/128"
#define CD_PICTURES_DIR "/metadata/neogeocd/images/128"
#define PIC_WORDS (2 + CAROUSEL_PIC_W * CAROUSEL_PIC_H) // {w, h, pixels}, as the files hold them
#define PIC_SLOTS 8 // the carousel shows four at most
#define PIC_WANTS 4
#define PIC_PIECE 8192 // read a frame: about 4 ms on the card's SPI

static struct
{
    bool on;                  // the pictures' folder is on the card
    uint16_t *mem;            // PIC_SLOTS pictures, PSRAM, while the list is shown
    FIL *fil;                 // the picture being read
    int16_t game[PIC_SLOTS];  // the game each slot holds, -1: none
    uint32_t used[PIC_SLOTS]; // when it was last asked for
    uint32_t clock;
    int16_t want[PIC_WANTS]; // games whose pictures the carousel asked for
    uint8_t nwant;
    int8_t slot;   // the slot being read, -1: none
    int16_t into;  // its game
    uint32_t done; // bytes of it read
} pics = {false, nullptr, nullptr, {}, {}, 0, {}, 0, -1, -1, 0};

static void picturesClose()
{
    if (pics.slot >= 0)
        f_close(pics.fil);
    Frens::f_free(pics.fil);
    pics.fil = nullptr;
    psramFree(pics.mem); // the game's data takes PSRAM
    pics.mem = nullptr;
    pics.on = false;
    pics.slot = -1;
    pics.nwant = 0;
}

static void picturesOpen()
{
    picturesClose();
    for (int g = 0; g < ngames; g++)
        games[g].pic = 0; // not looked for yet
    for (int s = 0; s < PIC_SLOTS; s++)
        pics.game[s] = -1;
    FILINFO *fno = (FILINFO *)Frens::f_malloc(sizeof(FILINFO));
    const bool found = fno && ((f_stat(PICTURES_DIR, fno) == FR_OK && (fno->fattrib & AM_DIR)) ||
                               (ndiscs && f_stat(CD_PICTURES_DIR, fno) == FR_OK && (fno->fattrib & AM_DIR)));
    Frens::f_free(fno);
    pics.on = found;
    if (pics.on)
    {
        pics.fil = (FIL *)Frens::f_malloc(sizeof(FIL));
        pics.mem = (uint16_t *)psramAlloc(PIC_SLOTS * PIC_WORDS * sizeof(uint16_t));
        if (!pics.fil || !pics.mem)
            picturesClose();
    }
    printf("Pictures: %s\n", pics.on ? PICTURES_DIR ", " CD_PICTURES_DIR
                              : found ? "none, no room for them"
                                      : "none, no " PICTURES_DIR " or " CD_PICTURES_DIR);
}

// The carousel asks while it draws: the picture if it is here, else nothing
// for now (the read is queued) or, for a game without one, the placeholder.
static const uint16_t *carouselPicture(int g)
{
    if (!pics.on)
        return nullptr;
    if (games[g].pic < 0)
        return ng_placeholder;
    for (int s = 0; s < PIC_SLOTS; s++)
        if (pics.game[s] == g)
        {
            pics.used[s] = ++pics.clock;
            return pics.mem + s * PIC_WORDS;
        }
    bool queued = pics.slot >= 0 && pics.into == g;
    for (int i = 0; i < pics.nwant && !queued; i++)
        queued = pics.want[i] == g;
    if (!queued && pics.nwant < PIC_WANTS)
        pics.want[pics.nwant++] = (int16_t)g;
    return nullptr;
}

// g's picture file opened, its header read: by its folder's name, else by
// its MAME set's (Darksoft shortens a few names)
static bool pictureFile(const char *dir, const char *name, char *path, size_t n)
{
    snprintf(path, n, "%s/%c/%s.555", dir, tolower((unsigned char)name[0]), name);
    if (f_open(pics.fil, path, FA_READ) != FR_OK)
        return false;
    uint16_t wh[2] = {};
    UINT br = 0;
    if (f_read(pics.fil, wh, sizeof(wh), &br) == FR_OK && br == sizeof(wh) && wh[0] == CAROUSEL_PIC_W &&
        wh[1] == CAROUSEL_PIC_H && f_size(pics.fil) == PIC_WORDS * sizeof(uint16_t))
        return true;
    printf("Pictures: %s is not a %dx%d picture\n", path, CAROUSEL_PIC_W, CAROUSEL_PIC_H);
    f_close(pics.fil);
    return false;
}

// a disc's: by its sheet's name (discSheet()), as tools/mkpictures.py --cd
// names them
static bool discPictureOpen(int g)
{
    const size_t n = sizeof(CD_PICTURES_DIR) + FF_MAX_LFN + 8;
    char *path = (char *)Frens::f_malloc(2 * n);
    if (!path)
        return false;
    discSheet(g, path + n, n);
    const bool ok = pictureFile(CD_PICTURES_DIR, path + n, path, n);
    Frens::f_free(path);
    return ok;
}

static bool pictureOpen(int g)
{
    if (games[g].cd)
        return discPictureOpen(g);
    const char *names[2] = {games[g].folder, games[g].id >= 0 ? ng_games[games[g].id].name : nullptr};
    for (const char *name : names)
    {
        if (!name || (name != names[0] && strcasecmp(name, names[0]) == 0))
            continue;
        char path[80];
        if (pictureFile(PICTURES_DIR, name, path, sizeof(path)))
            return true;
    }
    return false;
}

// A piece of a picture a frame; when it is whole the carousel draws again.
static void picturesRead()
{
    if (!pics.on)
        return;
    if (pics.slot < 0)
    {
        if (!pics.nwant)
            return;
        const int g = pics.want[0];
        memmove(pics.want, pics.want + 1, --pics.nwant * sizeof(pics.want[0]));
        if (!pictureOpen(g))
        {
            games[g].pic = -1; // the placeholder
            carouselRedraw();
            return;
        }
        int s = 0; // the slot asked for longest ago
        for (int i = 1; i < PIC_SLOTS; i++)
            if (pics.used[i] < pics.used[s])
                s = i;
        pics.slot = (int8_t)s;
        pics.game[s] = -1;
        pics.into = (int16_t)g;
        pics.done = 0;
        return; // the pixels from the next frame on
    }
    uint16_t *dst = pics.mem + pics.slot * PIC_WORDS;
    const uint32_t bytes = CAROUSEL_PIC_W * CAROUSEL_PIC_H * sizeof(uint16_t);
    const uint32_t n = bytes - pics.done < PIC_PIECE ? bytes - pics.done : PIC_PIECE;
    UINT br = 0;
    const bool ok = f_read(pics.fil, (uint8_t *)(dst + 2) + pics.done, n, &br) == FR_OK && br == n;
    if (ok && (pics.done += n) < bytes)
        return;
    f_close(pics.fil);
    if (ok)
    {
        dst[0] = CAROUSEL_PIC_W;
        dst[1] = CAROUSEL_PIC_H;
        pics.game[pics.slot] = pics.into;
        pics.used[pics.slot] = ++pics.clock;
        games[pics.into].pic = 1;
    }
    else
    {
        printf("Pictures: cannot read %s's\n", gameSet(pics.into));
        games[pics.into].pic = -1;
    }
    pics.slot = -1;
    carouselRedraw();
}

// The views apply with both kinds on the card
static bool viewsOn()
{
    return ndiscs > 0 && ndiscs < ngames;
}

// The scan lists only complete folders; of them the view's
static bool carouselListed(int g)
{
    return !viewsOn() || listView == VIEW_ALL || (listView == VIEW_DISCS) == games[g].cd;
}

// The header: the program's name, or the view, its games and the next one
static char carouselHeader[41] = "picoNeoGeo";
static void viewHeader()
{
    static const char *const names[] = {"All games", "Cartridges", "Neo Geo CD"};
    static const char *const next[] = {"cartridges", "Neo Geo CD", "all games"};
    if (!viewsOn())
    {
        strcpy(carouselHeader, "picoNeoGeo");
        return;
    }
    const int n = listView == VIEW_ALL ? ngames : listView == VIEW_DISCS ? ndiscs : ngames - ndiscs;
    snprintf(carouselHeader, sizeof(carouselHeader), "%s (%d) - SELECT: %s", names[listView], n, next[listView]);
}

static const char *carouselSubtitle(int g)
{
    return games[g].sub;
}

static CarouselPort carousel = {carouselHeader, 0, CHOOSER_TIMEOUT_FRAMES, carouselListed,
                                carouselPicture, gameTitle, carouselSubtitle, fbLine};

// The pad as the carousel's buttons. START with SELECT is the settings menu.
static uint32_t carouselButtons(uint32_t a)
{
    typedef io::GamePadState::Button B;
    uint32_t b = 0;
    if (a & B::UP)
        b |= CAROUSEL_UP;
    if (a & B::DOWN)
        b |= CAROUSEL_DOWN;
    if (a & B::LEFT)
        b |= CAROUSEL_LEFT;
    if (a & B::RIGHT)
        b |= CAROUSEL_RIGHT;
    if ((a & (B::A | B::START)) && !(a & B::SELECT))
        b |= CAROUSEL_PLAY;
    if (a & ~(uint32_t)(B::UP | B::DOWN | B::LEFT | B::RIGHT | B::A | B::START))
        b |= CAROUSEL_OTHER;
    return b;
}

static void enterChooser()
{
    running = -1;
    carousel.count = ngames;
    viewHeader();
    picturesOpen();
    screenClear(SCR_BG);
    carouselBegin(carousel, readLastGame());
    state = State::Chooser;
}

// Where the board goes after booting, when a game is quit, or after a
// failure.
static void enterGames()
{
    if (ngames == 0 || !biosOk)
    {
        state = State::NoGames;
        drawNoGamesScreen();
    }
    else if (ngames == 1)
        startGame(0);
    else
    {
#if defined(NG_FORCE_SET) || defined(NG_FORCE_DISC)
        startGame(readLastGame());
        return;
#endif
        enterChooser();
    }
}

// ---------------------------------------------------------------------------
// Audio: the frames' stereo samples to whichever sink is active.
//
// I2S, see pico-galagino's main.cpp (from pico-mooncresta): the ring keeps a
// cushion of AUDIO_CUSHION samples in front of each frame's burst, refilled
// with silence when the sink has drained, and a frame pushes one sample less
// or more when the level drifts. A frame's sound is pushed in parts while the
// next picture is drawn. HDMI: the data-island queue is clocked with the
// display and topped up by time (pushHdmiDue()). Runs from SRAM.
// ---------------------------------------------------------------------------
#define AUDIO_CUSHION 512   // ~12 ms
#define AUDIO_TRIM_BAND 192 // drift tolerated before a frame is trimmed

static inline int16_t applyGain(int x, int gainQ8)
{
    int32_t v = (x * gainQ8) >> 8;
    if (v > 32767)
        v = 32767;
    else if (v < -32768)
        v = -32768;
    return (int16_t)v;
}

static inline int ringQueued()
{
#if EXT_AUDIO_IS_ENABLED
    return I2S_AUDIO_RING_SIZE - 1 - EXT_AUDIO_GET_FREE();
#else
    return 0;
#endif
}

static inline void ringPut(int16_t l, int16_t r)
{
#if EXT_AUDIO_IS_ENABLED
    EXT_AUDIO_ENQUEUE_SAMPLE(l, r);
#else
    (void)l;
    (void)r;
#endif
}

#if NG_FRAME_STATS
static uint64_t audioSq; // the pushed samples' energy, for the loudness in the stats
static uint32_t audioN;
static uint32_t diLevelMin = UINT32_MAX, diLevelMax; // the HDMI audio queue at a push
#endif

// A frame's sound goes out in parts (see rowHook()): `first` and `last` mark
// a frame's first and last part. The I2S ring's drift trim is decided at the
// first and applied at the last.
static int pushTrim = 0; // -1: one sample less this frame, +1: one more

static void __noinline __not_in_flash_func(pushAudio)(const int16_t *buf, int n, bool first, bool last)
{
    const bool mute = !settings.flags.audioEnabled;
#if NG_FRAME_STATS
    for (int i = 0; i < 2 * n; i++)
        audioSq += (uint32_t)(buf[i] * buf[i]);
    audioN += (uint32_t)(2 * n);
#endif
    if (first)
    {
        const int queued = ringQueued();
        pushTrim = 0;
        if (queued < AUDIO_CUSHION / 4)
        {
            for (int i = queued; i < AUDIO_CUSHION; i++)
                ringPut(0, 0);
        }
        else if (queued > AUDIO_CUSHION + AUDIO_TRIM_BAND)
            pushTrim = -1;
        else if (queued < AUDIO_CUSHION - AUDIO_TRIM_BAND)
            pushTrim = 1;
    }
    const int repeat = last && pushTrim > 0;
    if (last && pushTrim < 0)
        n--;

    int16_t l = 0, r = 0;
    for (int i = 0; i < n; i++)
    {
        l = mute ? 0 : buf[2 * i];
        r = mute ? 0 : buf[2 * i + 1];
#if ENABLE_VU_METER
        if (settings.flags.enableVUMeter)
            addSampleToVUMeter((int16_t)((l + r) / 2));
#endif
        ringPut(applyGain(l, EXT_AUDIO_GAIN_Q8), applyGain(r, EXT_AUDIO_GAIN_Q8));
    }
    if (repeat)
        ringPut(applyGain(l, EXT_AUDIO_GAIN_Q8), applyGain(r, EXT_AUDIO_GAIN_Q8));
}

// The sound goes to the I2S ring (pushAudio(), a frame at a time) or to HDMI.
static inline bool extAudio()
{
#if EXT_AUDIO_IS_ENABLED
    return settings.flags.useExtAudio || Frens::isHeadPhoneJackConnected();
#else
    return false;
#endif
}

// HDMI: the data-island queue (256 packets of 4 samples, 23 ms) is drained
// with the display, and has no cushion to speak of. It is topped up by time
// instead, to HDMI_TARGET samples, often (while a row waits for the display,
// after the game's frame). Each frame's sound is taken as soon as it is made.
// pico_shared drops packets above HSTX_AUDIO_DI_HIGH_WATERMARK (200).
#define HDMI_TARGET 768 // 192 packets, 17.4 ms
// The sound and the display run at nearly the same rate, but the queue gives
// out slightly more than SAMPLES_PER_FRAME a display frame (measured: about
// 30-140 samples a second more), so what is buffered (the queue and the
// frames made, not pushed yet) would run dry every few seconds. A frame's
// sound is therefore made a few samples longer or shorter (hdmiFrameLength(),
// at most HDMI_ADJUST_MAX: 0.5%, inaudible) to keep HDMI_FILL samples
// buffered when the next frame's sound is made: the margin for its being
// made later or sooner. When the queue does run dry (at the start, or a
// stall) it is given HDMI_DRY_CUSHION samples of silence.
#define HDMI_DRY_CUSHION 352 // 8 ms
#define HDMI_FILL 640        // 14.5 ms
#define HDMI_ADJUST_MAX 4
#define SAMPLES_MAX (SAMPLES_PER_FRAME + HDMI_ADJUST_MAX)
static const int16_t *hdmiSrc = nullptr; // the frame's sound being pushed, from hdmiPos on
static int hdmiPos = 0, hdmiLen = SAMPLES_PER_FRAME; // hdmiSrc's length

static void __not_in_flash_func(pushHdmi)(const int16_t *buf, int n)
{
    const bool mute = !settings.flags.audioEnabled;
#if NG_FRAME_STATS
    for (int i = 0; i < 2 * n; i++)
        audioSq += (uint32_t)(buf[i] * buf[i]);
    audioN += (uint32_t)(2 * n);
#endif
    for (int i = 0; i < n; i++)
    {
        const int16_t l = mute ? 0 : buf[2 * i], r = mute ? 0 : buf[2 * i + 1];
#if ENABLE_VU_METER
        if (settings.flags.enableVUMeter)
            addSampleToVUMeter((int16_t)((l + r) / 2));
#endif
        Frens::Video::audioPush(applyGain(l, DVI_AUDIO_GAIN_Q8), applyGain(r, DVI_AUDIO_GAIN_Q8));
    }
}

static const int16_t *hdmiNextFrame();
static int hdmiNextLength();
static void hdmiFrameDone();

// With the sound made on core1, core1 also pushes it to HDMI (soundTask()),
// so that the queue is topped up however long core0's frame takes; core0
// decides (hdmiToCore1(), each frame) and pushes only when core1 does not.
static volatile bool hdmiByCore1 = false; // core0 writes it
static volatile bool core1InHdmi = false; // core1: in its push, with hdmiByCore1 seen
static void hdmiTopUp();

static void __not_in_flash_func(pushHdmiDue)()
{
    if (hdmiByCore1 || extAudio())
        return;
    hdmiTopUp();
}

#if NG_FRAME_STATS
// Why the HDMI queue ran dry (core1's, read and cleared by the report): the
// time since the top-up before, the frames posted and not made yet, made and
// not pushed, and the time since core0's last post.
struct DryEv
{
    uint32_t gap, backlog, ready, sincePost;
};
static DryEv dryEv[6];
static volatile uint32_t nDry = 0, dryDrops = 0, topUpGapMax = 0;
static volatile uint32_t lastPostUs = 0;
static uint32_t lastTopUpUs = 0;
static volatile uint32_t soundPostedDiag = 0, soundDoneDiag = 0, soundPushedDiag = 0;
// samples pushed (made, and silence when dry), and the sound buffered (queue
// + made, not pushed) when core1 starts making a frame: min, max, sum, count
static volatile uint32_t pushedSamples = 0, cushionSamples = 0;
static volatile uint32_t bufMin = UINT32_MAX, bufMax = 0, bufSum = 0, bufN = 0, lenSum = 0;
#endif

#define HDMI_PIECE 64 // samples pushed between looks at the card's reader
static void __not_in_flash_func(hdmiTopUp)()
{
#if NG_FPS_LOG && !NG_FRAME_STATS
    {
        static uint32_t last = 0;
        const uint32_t now = time_us_32(), gap = now - last;
        last = now;
        if (hstx_di_queue_get_level() == 0)
        {
            const uint32_t i = dryNotes;
            dryNote[i % 8] = {frameCount, gap, dryBacklog, dryReady, drySincePost};
            __dmb();
            dryNotes = i + 1;
        }
    }
#endif
#if NG_FRAME_STATS
    {
        const uint32_t now = time_us_32(), gap = now - lastTopUpUs;
        lastTopUpUs = now;
        if (gap > topUpGapMax && gap < 1000000)
            topUpGapMax = gap;
        if (hstx_di_queue_get_level() == 0 && nDry < 6)
            dryEv[nDry] = {gap, soundPostedDiag - soundDoneDiag, soundDoneDiag - soundPushedDiag, now - lastPostUs};
        if (hstx_di_queue_get_level() == 0)
            nDry = nDry + 1;
    }
    const uint32_t lvl = hstx_di_queue_get_level();
    if (lvl < diLevelMin)
        diLevelMin = lvl;
    if (lvl > diLevelMax)
        diLevelMax = lvl;
#endif
    if (hstx_di_queue_get_level() == 0)
    {
        for (int i = 0; i < HDMI_DRY_CUSHION; i++)
            Frens::Video::audioPush(0, 0);
#if NG_FRAME_STATS
        cushionSamples = cushionSamples + HDMI_DRY_CUSHION;
#endif
    }
    for (;;)
    {
        const int level = (int)hstx_di_queue_get_level() * 4;
        if (level >= HDMI_TARGET)
            return;
        if (!hdmiSrc)
        {
            hdmiSrc = hdmiNextFrame();
            hdmiPos = 0;
            hdmiLen = hdmiNextLength();
            if (!hdmiSrc)
                return;
        }
        int n = HDMI_TARGET - level;
        if (n > hdmiLen - hdmiPos)
            n = hdmiLen - hdmiPos;
        if (n > HDMI_PIECE)
            n = HDMI_PIECE;
        pushHdmi(hdmiSrc + 2 * hdmiPos, n);
        if (get_core_num() == 1)
            sdstream_poll(); // the card's reader between pieces (a frame's push takes ~2 ms)
#if NG_FRAME_STATS
        pushedSamples = pushedSamples + (uint32_t)n;
#endif
        hdmiPos += n;
        if (hdmiPos >= hdmiLen)
        {
            hdmiSrc = nullptr;
            hdmiFrameDone();
        }
    }
}

// ---------------------------------------------------------------------------
// The YM2610's sound on core1.
//
// Frames are handed over through SOUND_SLOTS slots, frame i in slot i mod
// SOUND_SLOTS, with three counters: core0 copies a frame's register log into
// its slot and raises `posted`; core1 makes the sound of each frame posted
// and raises `done`; core0 pushes the sound of the frames done and raises
// `pushed`. A slot is only written by core1 between its post and its sound
// being done, and by core0 otherwise.
// ---------------------------------------------------------------------------
#define SOUND_SLOTS 4 // with the samples streamed a frame is held back (vstreamOn)
// The sound made: from a frame's being made (done) to its being pushed, in
// slot i mod AUDIO_SLOTS (a frame posted and not made yet needs none).
#define AUDIO_SLOTS 3
static_assert(SOUND_SLOTS == CD_SLOTS, "a frame's CD audio goes with its sound slot");
#define SLOT_LOG_MAX 256 // register writes a frame (a game makes up to about 150)
static bool soundOnCore1 = false;
static uint32_t (*core1Log)[SLOT_LOG_MAX]; // in PSRAM (main()): read once a frame
static volatile uint32_t postUs = 0;       // when core0 posted the last frame
static uint32_t soundScanned = 0;          // core1's: the frames whose log it looked at
static ng_ym_log_t core1Logs[SOUND_SLOTS];
static int16_t core1Audio[AUDIO_SLOTS][2 * SAMPLES_MAX];
static volatile int core1Len[AUDIO_SLOTS]; // the samples made in each slot
// core0 makes the sound itself only after core1 stopped answering
// (waitSoundDone()), when the slots are no longer used: into the first.
#define audioBuf (core1Audio[0])
static volatile uint32_t soundPosted = 0, soundDone = 0;
static volatile uint32_t soundPushed = 0; // core0's, or core1's while it pushes to HDMI
static uint32_t logDropped = 0;  // register writes past SLOT_LOG_MAX

#if NG_FRAME_STATS
static void statsStartCounter();
static volatile uint32_t synthUsSum = 0, synthUsMax = 0, synthFrames = 0; // core1's
#endif

// core1, with HDMI pushed by core1: the samples buffered (the queue, the rest
// of the frame being pushed, the frames made and not pushed yet)
static uint32_t __not_in_flash_func(hdmiBuffered)()
{
    const uint32_t made = soundDone - soundPushed;
    uint32_t b = hstx_di_queue_get_level() * 4;
    if (hdmiSrc)
        return b + (uint32_t)(hdmiLen - hdmiPos) + (made ? made - 1 : 0) * SAMPLES_PER_FRAME;
    return b + made * SAMPLES_PER_FRAME;
}

// The length of the next frame's sound: see HDMI_FILL. The buffered amount
// is smoothed (it moves with when the frames are posted); the length follows
// its distance from HDMI_FILL and the sum of that distance (so it settles at
// HDMI_FILL whatever the rates' difference), in 1/256 samples carried over.
static int __not_in_flash_func(hdmiFrameLength)(uint32_t buffered)
{
    static int32_t avg = HDMI_FILL * 16, sum = 0, frac = 0;
    avg += (int32_t)buffered - avg / 16;
    const int32_t err = HDMI_FILL - avg / 16;
    const int32_t sumMax = HDMI_ADJUST_MAX * 256 * 32;
    sum += err;
    if (sum > sumMax)
        sum = sumMax;
    if (sum < -sumMax)
        sum = -sumMax;
    int32_t t = frac + err * 256 / 96 + sum / 32;
    int32_t whole = t >= 0 ? t >> 8 : -((-t + 255) >> 8);
    frac = t - whole * 256;
    if (whole > HDMI_ADJUST_MAX || whole < -HDMI_ADJUST_MAX)
    {
        whole = whole > 0 ? HDMI_ADJUST_MAX : -HDMI_ADJUST_MAX;
        frac = 0;
    }
    return SAMPLES_PER_FRAME + (int)whole;
}

// ---------------------------------------------------------------------------
// The picture on core1 (ng_set_draw_async): core0 runs the machine and hands
// each row over as the 68000 passes its line; core1 draws it once the
// display has sent that row of the last picture, and makes the sound in
// between. Before anything that changes the picture core0 waits until the
// rows handed over are drawn (drawWait()), so each is what it would be drawn
// inline. core1's drawing is checked first in soundTask().
// ---------------------------------------------------------------------------
static volatile bool drawOnCore1 = false;
static bool __not_in_flash_func(rowDue)(int row);
static void drawInline();

// The display frame's start as core1 sees it (it looks often): an advance
// of the counter seen right after the last look, under a sequence count
// (odd while it is written) for core0 (takeCore1Sync()).
static volatile uint32_t c1Seq = 0, c1SyncCount = 0, c1SyncUs = 0;

// The display's frame counter, read where the back-end keeps it in a variable
// (pico_hdmi, pico_lcd's full frames) rather than through
// hstx_getframecounter(), in flash: core 1 fetching code from flash behind
// core 0's PSRAM traffic (the Neo Geo CD's above all) entered the HDMI
// driver's IRQ late, and the display fell out of step (see ng_fm.c's ssg_buf).
#if !FRENS_VIDEO_PICODVI && !FRENS_LCD_LINES
extern "C" volatile uint32_t video_frame_count;
static inline uint32_t frameCounterNow()
{
    return video_frame_count;
}
#else
static inline uint32_t frameCounterNow()
{
    return Frens::Video::frameCount();
}
#endif

static void __not_in_flash_func(core1WatchDisplay)()
{
    static uint32_t lastCount = 0, lastLookUs = 0;
    const uint32_t now = time_us_32(), c = frameCounterNow();
    if (c != lastCount)
    {
        if (now - lastLookUs < 8)
        {
            c1Seq = c1Seq + 1;
            __dmb();
            c1SyncCount = c;
            c1SyncUs = now;
            __dmb();
            c1Seq = c1Seq + 1;
        }
        lastCount = c;
    }
    lastLookUs = now;
}

// The rows handed over are drawn by whichever core is free: core1 between
// its sound, core0 while it waits for them (drawWait()); both at once when
// both are free (ng_video_work() keeps the sprite lists in order).
static int __not_in_flash_func(rowOk)(int row)
{
    return rowDue(row) ? 1 : 0;
}

// Between pieces of a frame's sound (ng_synth_set_yield()): the card's
// reader, on core1 (the sound is made on core0 when core1 stops answering).
static void __not_in_flash_func(synthYield)()
{
    if (get_core_num() == 1)
        sdstream_poll();
}

#if NG_FRAME_STATS
// core1's longest stretches per window: a row drawn, the HDMI top-up, the
// loop outside soundTask() (the display's driver), soundTask() as a whole
static volatile uint32_t c1RowMax = 0, c1HdmiMax = 0, c1OutMax = 0, c1TaskMax = 0;
static uint32_t c1TaskEnd = 0;
#endif

static void __not_in_flash_func(core1Draw)()
{
#if NG_FRAME_STATS
    for (;;)
    {
        const uint32_t t0 = time_us_32();
        if (!drawOnCore1 || !ng_video_work(rowOk))
            break;
        const uint32_t t = time_us_32() - t0;
        if (t > c1RowMax)
            c1RowMax = t;
        sdstream_poll();
    }
#else
    while (drawOnCore1 && ng_video_work(rowOk))
        sdstream_poll(); // the samples' reads, between rows
#endif
}

static void __not_in_flash_func(soundTask)()
{
    if (core1Hold)
    {
        core1Held = true; // see holdCore1()
        return;
    }
#if NG_FRAME_STATS
    const uint32_t taskT0 = time_us_32();
    if (c1TaskEnd && taskT0 - c1TaskEnd > c1OutMax && taskT0 - c1TaskEnd < 1000000)
        c1OutMax = taskT0 - c1TaskEnd;
    static bool counting = false; // the cycle counter is per core
    if (!counting)
    {
        statsStartCounter();
        counting = true;
    }
#endif
    core1WatchDisplay();
    core1Draw();
    sdstream_poll();
    const uint32_t done = soundDone, posted = soundPosted;
    bool make = done != posted && done - soundPushed < AUDIO_SLOTS;
    if (vstreamOn)
    {
        // each log looked at when it is posted; a frame's sound made once the
        // next one is posted (or when none comes: core0 waits for it)
        while (soundScanned != posted)
        {
            __dmb();
            ng_vcache_scan(&core1Logs[soundScanned % SOUND_SLOTS]);
            soundScanned++;
        }
        // (the machine held for the graphics' pages: the sound there is, with
        // its blocks read, now, so the sound goes on meanwhile)
        make = make && (posted - done >= 2 || (cpHolding && !ng_vcache_waiting) || time_us_32() - postUs > 20000);
    }
    else
        soundScanned = posted;
    if (make)
    {
        __dmb();
        const int slot = done % SOUND_SLOTS, aslot = done % AUDIO_SLOTS;
        int n = SAMPLES_PER_FRAME;
        if (hdmiByCore1)
        {
            const uint32_t b = hdmiBuffered();
            n = hdmiFrameLength(b);
#if NG_FRAME_STATS
            if (b < bufMin)
                bufMin = b;
            if (b > bufMax)
                bufMax = b;
            bufSum = bufSum + b;
            bufN = bufN + 1;
            lenSum = lenSum + (uint32_t)n;
#endif
        }
#if NG_FRAME_STATS
        const uint32_t t0 = time_us_32();
#endif
        ng_synth_frame_n(&core1Logs[slot], core1Audio[aslot], n);
        if (cdOn)
            ng_cd_mix(cdSlotAudio[slot], cdSlotLen[slot], core1Audio[aslot], n);
        core1Len[aslot] = n;
#if NG_FRAME_STATS
        const uint32_t t = time_us_32() - t0;
        synthUsSum = synthUsSum + t;
        if (t > synthUsMax)
            synthUsMax = t;
        synthFrames = synthFrames + 1;
#endif
        __dmb();
        soundDone = done + 1;
    }
    // HDMI (see hdmiToCore1())
    core1InHdmi = true;
    __dmb();
    if (hdmiByCore1)
    {
        if (soundPosted - soundPushed >= SOUND_SLOTS && soundDone != soundPushed)
        {
            // core0 waits for a slot (postSound()): the oldest frame's sound
            // is dropped, or what is left of it
            hdmiSrc = nullptr;
            __dmb();
            soundPushed = soundPushed + 1;
#if NG_FRAME_STATS
            dryDrops = dryDrops + 1;
#endif
        }
#if NG_FRAME_STATS
        soundPostedDiag = soundPosted;
        soundDoneDiag = soundDone;
        soundPushedDiag = soundPushed;
#elif NG_FPS_LOG
        dryBacklog = soundPosted - soundDone;
        dryReady = soundDone - soundPushed;
        drySincePost = time_us_32() - postUs;
#endif
#if NG_FRAME_STATS
        const uint32_t h0 = time_us_32();
#endif
        hdmiTopUp();
#if NG_FRAME_STATS
        const uint32_t h = time_us_32() - h0;
        if (h > c1HdmiMax)
            c1HdmiMax = h;
#endif
    }
    __dmb();
    core1InHdmi = false;
#if NG_FRAME_STATS
    c1TaskEnd = time_us_32();
    if (c1TaskEnd - taskT0 > c1TaskMax)
        c1TaskMax = c1TaskEnd - taskT0;
#endif
}

// core0: whether core1 pushes the sound to HDMI. When it stops, core0 waits
// until core1 is out of its push, and owns hdmiSrc and soundPushed again.
static void __not_in_flash_func(hdmiToCore1)(bool on)
{
    if (on == hdmiByCore1)
        return;
    __dmb();
    hdmiByCore1 = on;
    __dmb();
    if (!on)
    {
        while (core1InHdmi)
            tight_loop_contents();
        __dmb();
    }
}

// Waits until core1 has made the sound of frames up to `frames`. A core1 that
// does not answer (it should within a frame) makes the sound go back to core0.
static void __not_in_flash_func(waitSoundDone)(uint32_t frames)
{
    const uint64_t t0 = Frens::time_us();
    while ((int32_t)(soundDone - frames) < 0)
    {
        if (Frens::time_us() - t0 > 100000)
        {
            printf("Sound on core1 does not answer: on core0 from now on\n");
            video_output_set_background_task(nullptr);
            hdmiByCore1 = false;
            soundOnCore1 = false;
            drawInline();
            soundDone = soundPosted;
            break;
        }
        tight_loop_contents();
    }
    __dmb();
}

// core1 idle, nothing pending: before the machine is reset or set up, and
// around the settings menu. The sound not pushed yet is dropped.
static void waitSound()
{
    sdstream_run(0); // the card FatFs's again (the menu, a game started)
    hdmiToCore1(false);
    hdmiSrc = nullptr;
    audioPending = false;
    if (!soundOnCore1)
        return;
    // core1 makes a frame only into a free slot of the sound made
    // (AUDIO_SLOTS, one fewer than the frames posted can be): nothing pushes
    // now, so the frames made are dropped as it needs their slots - else it
    // waits for a push that does not come and the sound goes to core0
    const uint64_t t0 = Frens::time_us();
    while (soundDone != soundPosted && Frens::time_us() - t0 < 100000)
    {
        if (soundDone - soundPushed >= AUDIO_SLOTS)
            soundPushed = soundPushed + 1;
        tight_loop_contents();
    }
    waitSoundDone(soundPosted);
    soundPushed = soundPosted;
}

// A game started: the sound from its start.
static void soundStart()
{
    waitSound();
}

static void __not_in_flash_func(postSound)(const ng_ym_log_t *log)
{
    if (hdmiByCore1 && soundPosted - soundPushed >= SOUND_SLOTS)
    {
        // the slot is still taken: core1 drops that frame's sound
        const uint32_t t0 = time_us_32();
        while (soundPosted - soundPushed >= SOUND_SLOTS && time_us_32() - t0 < 100000)
            tight_loop_contents();
        if (soundPosted - soundPushed >= SOUND_SLOTS)
            hdmiToCore1(false); // and dropped below
        __dmb();
    }
    if (soundPosted - soundPushed >= SOUND_SLOTS)
    {
        // the slot is still taken (not pushed yet): drop that frame's sound
        waitSoundDone(soundPushed + 1);
        if (hdmiSrc == core1Audio[soundPushed % AUDIO_SLOTS])
            hdmiSrc = nullptr; // HDMI was pushing it
        soundPushed++;
    }
    const int slot = soundPosted % SOUND_SLOTS;
    int n = log->n;
    if (n > SLOT_LOG_MAX)
    {
        logDropped += (uint32_t)(n - SLOT_LOG_MAX);
        n = SLOT_LOG_MAX;
    }
    memcpy(core1Log[slot], log->entry, sizeof(uint32_t) * (size_t)n);
    core1Logs[slot].entry = core1Log[slot];
    core1Logs[slot].n = n;
    core1Logs[slot].samples = log->samples;
    if (cdOn)
    {
        // the frame's CD audio, which core1 mixes into its sound
        const int16_t *cda = nullptr;
        int m = ng_cd_audio(&cda);
        if (m > NG_CD_AUDIO_FRAME_MAX)
            m = NG_CD_AUDIO_FRAME_MAX;
        if (m > 0)
            memcpy(cdSlotAudio[slot], cda, sizeof(int16_t) * 2 * (size_t)m);
        cdSlotLen[slot] = m > 0 ? m : 0;
    }
    postUs = time_us_32();
    __dmb();
    soundPosted = soundPosted + 1;
#if NG_FRAME_STATS
    lastPostUs = time_us_32();
#endif
}

// The sound to push (I2S): the oldest frame made, or nothing when there is
// none yet.
static const int16_t *__not_in_flash_func(core1SoundToPush)()
{
    if (soundPosted - soundPushed < SOUND_SLOTS - 1)
        return nullptr;
    waitSoundDone(soundPushed + 1);
    if (!soundOnCore1)
        return nullptr;
    const int16_t *audio = core1Audio[soundPushed % AUDIO_SLOTS];
    soundPushed++;
    return audio;
}

// The sound of the frame just run: made here, or handed to core1.
static void __not_in_flash_func(makeSound)()
{
    const ng_ym_log_t log = ng_ym_take_log();
    if (soundOnCore1)
    {
        postSound(&log);
        return;
    }
    ng_synth_frame_n(&log, audioBuf, SAMPLES_PER_FRAME);
    if (cdOn)
        ng_cd_audio_mix(audioBuf, SAMPLES_PER_FRAME);
    audioPending = true;
}

// HDMI's next frame of sound: the oldest one made and not pushed yet, or
// none. Its slot stays taken (`pushed` is raised by hdmiFrameDone()) while it
// is pushed.
static const int16_t *__not_in_flash_func(hdmiNextFrame)()
{
    if (soundOnCore1)
    {
        if (soundDone == soundPushed)
            return nullptr;
        __dmb();
        return core1Audio[soundPushed % AUDIO_SLOTS];
    }
    return audioPending ? audioBuf : nullptr;
}

static int __not_in_flash_func(hdmiNextLength)()
{
    if (soundOnCore1)
        return core1Len[soundPushed % AUDIO_SLOTS];
    return SAMPLES_PER_FRAME;
}

static void __not_in_flash_func(hdmiFrameDone)()
{
    if (soundOnCore1)
        soundPushed++;
    else
        audioPending = false;
}

// The sound switched from HDMI to I2S (the headphone jack): the frame HDMI
// was pushing is dropped.
static void __not_in_flash_func(hdmiRelease)()
{
    hdmiToCore1(false);
    if (hdmiSrc)
    {
        hdmiSrc = nullptr;
        hdmiFrameDone();
    }
}

// I2S: the sound to push in this frame, an earlier frame's, or none yet.
static const int16_t *__not_in_flash_func(frameSoundToPush)()
{
    if (soundOnCore1)
        return core1SoundToPush();
    if (!audioPending)
        return nullptr;
    audioPending = false;
    return audioBuf;
}

// I2S: part `part` of PUSH_PARTS of a frame's sound. In parts between rows,
// so that the push does not hold up one row (see rowHook()).
#define PUSH_PARTS 4
static void __not_in_flash_func(pushSoundPart)(const int16_t *audio, int part)
{
    const int a = SAMPLES_PER_FRAME * part / PUSH_PARTS, b = SAMPLES_PER_FRAME * (part + 1) / PUSH_PARTS;
    pushAudio(audio + 2 * a, b - a, part == 0, part == PUSH_PARTS - 1);
}

// ---------------------------------------------------------------------------
// Frame pacing and the rows, in step with the display.
//
// The display's frame counter advances at the start of its vertical sync
// (480p: line 10 of 525); the canvas's row y is sent 2 + 33 + 2 * y lines
// later, on two lines. A game frame belongs to a display frame: its rows are
// drawn after the display has sent them in that frame (rowHook waits for
// it), and must be drawn before the display comes back to them a frame
// later, so the display shows the picture whole in the next frame. The
// game's frame starts as soon as the one before it is done: its vertical
// blank (the 68000's work before the first row) overlaps the end of the
// display's frame. A frame too late for its display frame is not drawn: the
// display shows the last picture again while the machine catches up.
//
// The display frame's start is known from the moments the counter is seen to
// advance while core0 waits (a wait spans the start of most frames); between
// them it is counted on, a display frame apart: 800 x 525 pixels at 25.2 MHz
// (the HSTX clock's 126 MHz / 5 at both clocks), 16666.67 us, checked against
// the starts seen (frameNs). It was taken as 16683 us (59.94 Hz), 16 us a frame
// too long: in heavy play with the music on, where no core sees a frame start
// for seconds, the start counted on was late by up to milliseconds, so rows
// were drawn as the display sent them (thin lines across the picture) while
// the checks, counting on the same start, saw them in time.
// ---------------------------------------------------------------------------
#define DISPLAY_FRAME_NS 16666667u
#define DISPLAY_FRAME_US 16667u
#define DISPLAY_LINE_NS ((DISPLAY_FRAME_US * 1000u) / 525u)
static inline uint32_t rowSentUs(int y) // canvas row y starts being sent, after the frame's start
{
    return ((uint32_t)(2 + 33 + 2 * y) * DISPLAY_LINE_NS) / 1000u;
}
// a row is drawn this long after the display started sending the row below it
#define BEAM_MARGIN_US 30u
// and must be done this long before the display sends it again
#define ROW_DEADLINE_US 100u
// The latest a frame may start after its display frame began and still be
// drawn: its rows must keep ahead of the display's next pass. With the
// drawing on core1 (and core0 when it waits) a frame that ends late (a busy
// picture's lower part takes longer to draw than the display takes to send
// it) is caught up in the next one's upper rows, which are drawn at once.
#define DRAW_START_LIMIT_US 9000u

static inline uint32_t displayFrameCounter()
{
    return frameCounterNow();
}

static uint32_t syncCount = 0, syncUs = 0; // a display frame start seen as it happened
static bool synced = false;
static uint32_t frameNs = DISPLAY_FRAME_NS; // the display frame's length, measured
static uint32_t refCount = 0, refUs = 0;    // the first start seen, for frameNs
static bool refSet = false;

static inline uint32_t __not_in_flash_func(displayStartUs)(uint32_t frame)
{
    const int32_t d = (int32_t)(frame - syncCount); // (core1's start seen can be the next frame's)
    return syncUs + (uint32_t)(int32_t)(((int64_t)d * frameNs) / 1000);
}

#if NG_FPS_LOG && !NG_FRAME_STATS
static uint32_t displayFrameNs()
{
    return frameNs;
}
#endif

// a start this far from the one counted on is set aside (those seen are
// within a few us), until a second agrees with it this closely
#define SYNC_MOVED_US 50u
#define SYNC_AGREE_US 100u

// a display frame start seen as it happened (frame c's, at us)
static void __not_in_flash_func(noteSync)(uint32_t c, uint32_t us)
{
#if NG_FPS_LOG && !NG_FRAME_STATS
    if (synced)
    {
        const uint32_t age = c - syncCount;
        int32_t e = (int32_t)(displayStartUs(c) - us), eo = (int32_t)(syncUs + age * 16683u - us);
        e = e < 0 ? -e : e;
        eo = eo < 0 ? -eo : eo;
        if (age > syncAgeMax)
            syncAgeMax = age;
        if ((uint32_t)e > syncErrMax)
            syncErrMax = (uint32_t)e;
        if ((uint32_t)eo > syncErrOldMax)
            syncErrOldMax = (uint32_t)eo;
    }
#endif
    // A start seen far from those counted on: the display's frame has moved
    // (its driver rebuilt the output, "HSTX resync performed!", after its
    // frame counter had run fast for a while), or a look went wrong. It is
    // set aside until a second one agrees with it; the frame's length is then
    // measured afresh from there. (Before, a move left the length measured
    // across it, some 60 us short, until the reference was renewed 100000
    // frames later: the start counted on drifted by milliseconds and the rows
    // were drawn as the display sent them, thin black lines across the
    // picture, while the checks, counting on the same start, saw them in time.)
    if (synced)
    {
        static bool moveSeen = false;
        static uint32_t moveCount = 0, moveUs = 0;
        const int32_t e = (int32_t)(us - displayStartUs(c));
        if (e > (int32_t)SYNC_MOVED_US || e < -(int32_t)SYNC_MOVED_US)
        {
            const int32_t d = (int32_t)(c - moveCount);
            const int32_t e2 =
                (int32_t)(us - moveUs - (uint32_t)(int32_t)(((int64_t)d * DISPLAY_FRAME_NS) / 1000));
            if (!moveSeen || d <= 0 || e2 > (int32_t)SYNC_AGREE_US || e2 < -(int32_t)SYNC_AGREE_US)
            {
                moveSeen = true;
                moveCount = c;
                moveUs = us;
                syncSetAside++;
                syncSetAsideErr = e;
                return;
            }
            moveSeen = false;
            refSet = false;
            frameNs = DISPLAY_FRAME_NS;
            syncMoves++;
        }
        else
            moveSeen = false;
    }
    if (!refSet || c - refCount > 100000u)
    {
        refSet = true;
        refCount = c;
        refUs = us;
    }
    else if (c - refCount >= 600u)
    {
        const uint32_t ns = (uint32_t)(((uint64_t)(us - refUs) * 1000u) / (c - refCount));
        if (ns > 16500000u && ns < 16900000u)
            frameNs = ns;
    }
    syncCount = c;
    syncUs = us;
    synced = true;
}
static uint32_t seenCount = 0, seenUs = 0; // the counter at the last look, and when
static uint32_t target = 0;               // the display frame of the game frame running
static volatile uint32_t frameStartUs = 0; // its start (core1 draws by it)
static bool drawing = false;              // this frame is drawn
static uint32_t rowWaitUs = 0;            // this frame's waits for the display

// A look at the display's frame counter: an advance seen right after the
// last look (a wait loop's) is its moment.
static inline void __not_in_flash_func(watchDisplay)()
{
    const uint32_t now = time_us_32(), c = displayFrameCounter();
    if (c != seenCount)
    {
        if (now - seenUs < 8)
            noteSync(c, now);
        seenCount = c;
    }
    seenUs = now;
}

// core1's latest exact display frame start (see core1WatchDisplay()), when
// there is a new one
static void takeCore1Sync()
{
    static uint32_t seen = 0;
    uint32_t q, cnt, us;
    do
    {
        q = c1Seq;
        __dmb();
        cnt = c1SyncCount;
        us = c1SyncUs;
        __dmb();
    } while ((q & 1) || q != c1Seq);
    if (q == seen || q == 0)
        return;
    seen = q;
    noteSync(cnt, us);
}

#if NG_FRAME_STATS
struct Stats
{
    uint32_t frames, drawn, late, dropped, torn_rows, torn_frames;
    uint32_t work_sum, work_max, wait_sum, idle_sum;
    uint32_t hist[64]; // the frames' work, in 0.5 ms steps
    int32_t slack_min; // the least time a row was drawn before its deadline, us
    uint32_t prof0[4];
    uint64_t t0;
    uint32_t disp0, underruns0, underruns60;
    // per kind of frame, drawn [1] or not [0]: frames, work, the 68000 and
    // the rest (work less the rows, the line lists and the Z80), the fix
    // layer, cache accesses and misses (XIP: flash and PSRAM), sprite rows
    uint32_t k_n[2], k_work[2], k_rest[2], k_fix[2], k_acc[2], k_miss[2], k_rows[2], k_listed[2];
    uint32_t prof_frame[4], rows_frame, listed_frame;
    uint32_t m68k_spins, z80_spins, fetch_waits, vlog_full, vram_same;
    // the late frames: when their pace was decided (after their display
    // frame began), and the frame before them: its run's end (after its
    // display frame began), its sound's push, and the time to the pace
    struct
    {
        uint32_t since, prevEnd, prevSound, between;
    } lateEv[6];
    uint32_t nLate;
};
static Stats stats;
static uint32_t lastEndRel, lastSoundUs, lastEndUs; // the frame before
static bool rowTorn = false;
#endif

// Called by the core just before it draws row `row` of the picture: waits
// until the display has sent that row (of the last picture). The sound is
// topped up while it waits; for I2S a frame's sound goes out in parts.
static int16_t const *i2sPushing = nullptr;
static int i2sParts = 0;

#if NG_FRAME_STATS
static void statsDrain();
#endif

// the display has sent row `row` (and the one below) of the last picture
static bool __not_in_flash_func(rowDue)(int row)
{
    const uint32_t due = frameStartUs + rowSentUs(PIC_Y + row + 1) + BEAM_MARGIN_US;
    return (int32_t)(time_us_32() - due) >= 0;
}

// The frame rate's overlay: two digits over the picture's top left, stamped
// into each of its rows 0-7 just after the row is drawn (by the core that drew
// it), so that every picture goes out with it, however late the 68000's frame
// ends. The font's rows are kept in SRAM, made again when the number changes.
static volatile bool fpsOverlayOn = false;
static uint16_t fpsGlyph[FONT_CHAR_HEIGHT]; // bit x: pixel x of 16 set
static uint32_t fpsGlyphOf = ~0u;
static uint16_t *fpsRow0; // the picture's row 0 (rows SCREENWIDTH apart, as the drawing's)

static void fpsOverlayUpdate()
{
    const bool on = settings.flags.displayFrameRate;
    if (on && fps != fpsGlyphOf)
    {
        const char s[2] = {(char)('0' + (fps / 10) % 10), (char)('0' + fps % 10)};
        for (int line = 0; line < FONT_CHAR_HEIGHT; line++)
            fpsGlyph[line] = (uint16_t)((uint8_t)getcharslicefrom8x8font(s[0], line) |
                                        (uint8_t)getcharslicefrom8x8font(s[1], line) << 8);
        fpsGlyphOf = fps;
    }
    if (!fpsRow0)
        fpsRow0 = fbLine(PIC_Y);
    fpsOverlayOn = on;
}

static void __not_in_flash_func(rowDrawn)(int row)
{
    if (row >= FONT_CHAR_HEIGHT || !fpsOverlayOn)
        return;
    uint16_t *dst = fpsRow0 + row * SCREENWIDTH;
    uint32_t bits = fpsGlyph[row];
    for (int x = 0; x < 2 * FONT_CHAR_WIDTH; x++, bits >>= 1)
        dst[x] = (bits & 1) ? 0x7fff : 0x0000;
}

// The row hook on core1 (rowDue() was waited for): the stats.
static void __not_in_flash_func(rowHookCore1)(int row)
{
#if NG_FPS_LOG && !NG_FRAME_STATS
    if ((int32_t)(frameStartUs + DISPLAY_FRAME_US + rowSentUs(PIC_Y + row) - ROW_DEADLINE_US - time_us_32()) < 0)
        tornRowsLog = tornRowsLog + 1;
#endif
#if NG_FRAME_STATS
    {
        const int32_t slack = (int32_t)(frameStartUs + DISPLAY_FRAME_US + rowSentUs(PIC_Y + row) - ROW_DEADLINE_US -
                                        time_us_32());
        if (slack < 0)
        {
            stats.torn_rows++;
            rowTorn = true;
        }
        if (slack < stats.slack_min)
            stats.slack_min = slack;
    }
#endif
}

static void rowHook(int row);

// core0: until core1 has drawn the rows handed over (counted as a wait, not
// work). A core1 that does not draw makes the drawing come back here.
#if NG_FRAME_STATS
static uint32_t waitIdleUs = 0; // this frame's waits with nothing to draw (rows not due yet)
#endif
static void __not_in_flash_func(drawWait)()
{
    const uint32_t t0 = time_us_32();
    while (ng_video_pending() > 0)
    {
#if NG_FRAME_STATS
        const uint32_t a = time_us_32();
        if (!ng_video_work(rowOk))
            waitIdleUs += time_us_32() - a;
#else
        ng_video_work(rowOk);
#endif
        if (time_us_32() - t0 > 200000)
        {
            printf("Drawing on core1 does not answer: on core0 from now on\n");
            drawInline();
            break;
        }
        tight_loop_contents();
    }
    __dmb();
    rowWaitUs += time_us_32() - t0;
}

// The drawing on core1 (from the start) or inline (when core1 stops
// answering): the rows still handed over are drawn here.
static void drawOnCore1Start()
{
    ng_set_row_hook(rowHookCore1);
    ng_set_draw_async(drawWait);
    __dmb();
    drawOnCore1 = true;
}

static void drawInline()
{
    drawOnCore1 = false;
    __dmb();
    ng_set_draw_async(nullptr);
    ng_set_row_hook(rowHook);
    while (ng_video_pending() > 0)
        ng_video_work(nullptr);
}

static void __not_in_flash_func(rowHook)(int row)
{
    const uint32_t due = frameStartUs + rowSentUs(PIC_Y + row + 1) + BEAM_MARGIN_US;
    uint32_t now = time_us_32();
    if ((int32_t)(now - due) < 0)
    {
        const bool ext = extAudio();
        const uint32_t w0 = now;
        seenUs = now;
        while ((int32_t)((now = time_us_32()) - due) < 0)
        {
            watchDisplay();
            if (!ext)
                pushHdmiDue();
#if NG_FRAME_STATS
            statsDrain();
#endif
        }
        rowWaitUs += now - w0;
    }
#if NG_FPS_LOG && !NG_FRAME_STATS
    if ((int32_t)(frameStartUs + DISPLAY_FRAME_US + rowSentUs(PIC_Y + row) - ROW_DEADLINE_US - now) < 0)
        tornRowsLog = tornRowsLog + 1;
#endif
#if NG_FRAME_STATS
    {
        const int32_t slack = (int32_t)(frameStartUs + DISPLAY_FRAME_US + rowSentUs(PIC_Y + row) - ROW_DEADLINE_US -
                                        now);
        if (slack < 0)
        {
            stats.torn_rows++;
            rowTorn = true;
        }
        if (slack < stats.slack_min)
            stats.slack_min = slack;
    }
#endif
    if ((row & 63) == 0)
    {
        if (!extAudio())
            pushHdmiDue();
        else
        {
            const int part = row >> 6;
            if (part == 0)
            {
                hdmiRelease();
                i2sPushing = frameSoundToPush();
                i2sParts = 0;
            }
            if (i2sPushing && i2sParts == part && part < PUSH_PARTS)
            {
                pushSoundPart(i2sPushing, part);
                i2sParts++;
            }
        }
    }
}

// The sound, in a frame that did not draw (or the parts a drawn one left):
// HDMI topped up, or for I2S the rest of a frame's sound.
static void __not_in_flash_func(pushFrameSound)()
{
    if (!extAudio())
    {
        pushHdmiDue();
        return;
    }
    if (!drawing || drawOnCore1)
    {
        hdmiRelease();
        i2sPushing = frameSoundToPush();
        i2sParts = 0;
    }
    for (; i2sPushing && i2sParts < PUSH_PARTS; i2sParts++)
        pushSoundPart(i2sPushing, i2sParts);
    i2sPushing = nullptr;
}

// At the start of a game frame: its display frame, and whether it is drawn.
static void paceFrame(bool init)
{
    if (init)
    {
        // a display frame's start seen exactly: the game's frame begins with it
        const uint32_t c = displayFrameCounter();
        while (displayFrameCounter() == c)
            tight_loop_contents();
        seenUs = time_us_32();
        seenCount = displayFrameCounter();
        noteSync(seenCount, seenUs);
        target = syncCount - 1; // the next frame (paceFrame(false)) takes this display frame
        frameStartUs = syncUs;
        drawing = true;
        ng_set_draw(1);
        return;
    }
    target++;
    watchDisplay();
    takeCore1Sync();
    const int32_t lag = (int32_t)(displayFrameCounter() - target);
    if (lag > 0)
    {
        // more than a frame behind: on with the display's frame, not drawn
        target = displayFrameCounter();
        drawing = false;
#if NG_FRAME_STATS
        stats.late++;
        stats.dropped += (uint32_t)lag;
#elif NG_FPS_LOG
        fpsl.late++;
        fpsl.dropped += (uint32_t)lag;
#endif
    }
    else if (lag == 0)
    {
        // the display frame has begun: drawn only when early in it (its
        // start as estimated may still be a few us ahead)
        const int32_t since = (int32_t)(time_us_32() - displayStartUs(target));
        drawing = synced && since < (int32_t)DRAW_START_LIMIT_US;
#if NG_FPS_LOG && !NG_FRAME_STATS
        fpsl.late += !drawing;
#endif
#if NG_FRAME_STATS
        if (!drawing)
        {
            stats.late++;
            if (stats.nLate < 6)
                stats.lateEv[stats.nLate++] = {(uint32_t)since, lastEndRel, lastSoundUs, time_us_32() - lastEndUs};
        }
#endif
    }
    else
    {
        // early: the frame's vertical blank runs before the display frame
        // begins (rowHook waits for its rows); more than a frame early
        // (cannot be, but) waits
        while ((int32_t)(displayFrameCounter() - target) < -1)
            watchDisplay();
        drawing = synced;
    }
    frameStartUs = displayStartUs(target);
    ng_set_draw(drawing);
}

// After the pager's hold (cpagerHold(), at the line start before the picture's
// first row): a frame now as late as one paceFrame() would not draw is not
// drawn, and the last picture stays (its rows would tear).
static void afterHold()
{
    if (drawing && (int32_t)(time_us_32() - frameStartUs) > (int32_t)DRAW_START_LIMIT_US)
    {
        drawing = false;
        ng_set_draw(0);
        cpst.undrawn++;
    }
}

// ---------------------------------------------------------------------------
// Stats (NG_FRAME_STATS): per window of 300 frames over the serial console.
// ---------------------------------------------------------------------------
#if NG_FRAME_STATS
#include "hardware/structs/m33.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/clocks.h"

extern "C" uint32_t __not_in_flash_func(ng_cycles)(void)
{
    return m33_hw->dwt_cyccnt;
}

static void statsStartCounter()
{
    m33_hw->demcr |= M33_DEMCR_TRCENA_BITS;
    m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;
}

static void statsWindowStart()
{
    memset(&stats, 0, sizeof(stats));
    stats.t0 = Frens::time_us();
    stats.disp0 = displayFrameCounter();
    stats.underruns0 = hstx_di_queue_get_underrun_count();
    stats.slack_min = INT32_MAX;
    memcpy(stats.prof0, ng_prof, sizeof(stats.prof0));
    memcpy(stats.prof_frame, ng_prof, sizeof(stats.prof_frame));
    const ng_stats_t *s = ng_stats();
    stats.rows_frame = s->c_rows;
    stats.listed_frame = s->listed;
    stats.m68k_spins = s->m68k_spins;
    stats.fetch_waits = s->fetch_waits;
    stats.vlog_full = s->vlog_full;
    stats.vram_same = s->vram_same;
    stats.z80_spins = s->z80_spins;
    synthUsSum = synthUsMax = synthFrames = 0;
}

// ---------------------------------------------------------------------------
// PC sampling (CMake NG_PC_PROFILE, with NG_FRAME_STATS): a timer interrupt
// on core0 every PCP_PERIOD_US notes where core0 was, in 32-byte buckets of
// SRAM and flash (counts in PSRAM), from frame PCP_FROM to PCP_TO; then the
// buckets with at least 0.05% of the samples are printed as "pcp <address>
// <count>" (hosttest/pcprof.py maps them to functions).
// ---------------------------------------------------------------------------
#if NG_PC_PROFILE
#include "hardware/irq.h"
#include "hardware/timer.h"
#define PCP_PERIOD_US 50
#define PCP_FROM 2400
#define PCP_TO 6000
#define PCP_SRAM_SIZE 0x82000u
#define PCP_FLASH_SIZE 0x100000u
#define PCP_BUCKETS ((PCP_SRAM_SIZE + PCP_FLASH_SIZE) >> 5)
static uint32_t *pcpCounts;
static volatile uint32_t pcpTotal, pcpOther;
static volatile bool pcpOn;
static int pcpAlarm = -1;

extern "C" void __not_in_flash_func(pcpSample)(const uint32_t *frame)
{
    timer_hw->intr = 1u << pcpAlarm;
    timer_hw->alarm[pcpAlarm] = timer_hw->timerawl + PCP_PERIOD_US;
    if (!pcpOn)
        return;
    const uint32_t pc = frame[6]; // the exception frame: r0-r3, r12, lr, pc, xpsr
    pcpTotal = pcpTotal + 1;
    if (pc - 0x20000000u < PCP_SRAM_SIZE)
        pcpCounts[(pc - 0x20000000u) >> 5]++;
    else if (pc - 0x10000000u < PCP_FLASH_SIZE)
        pcpCounts[(PCP_SRAM_SIZE + (pc - 0x10000000u)) >> 5]++;
    else
        pcpOther = pcpOther + 1;
}

extern "C" void __attribute__((naked)) __not_in_flash_func(pcpIsr)(void)
{
    __asm volatile("tst lr, #4\n"
                   "ite eq\n"
                   "mrseq r0, msp\n"
                   "mrsne r0, psp\n"
                   "b pcpSample\n");
}

static void pcpStart()
{
    pcpCounts = (uint32_t *)psramAlloc(PCP_BUCKETS * sizeof(uint32_t));
    if (!pcpCounts)
        return;
    memset(pcpCounts, 0, PCP_BUCKETS * sizeof(uint32_t));
    pcpAlarm = hardware_alarm_claim_unused(true);
    const uint irq = timer_hardware_alarm_get_irq_num(timer_hw, pcpAlarm);
    irq_set_exclusive_handler(irq, pcpIsr);
    hw_set_bits(&timer_hw->inte, 1u << pcpAlarm);
    irq_set_enabled(irq, true);
    timer_hw->alarm[pcpAlarm] = timer_hw->timerawl + PCP_PERIOD_US;
    printf("PC sampling every %d us on alarm %d, frames %d-%d\n", PCP_PERIOD_US, pcpAlarm, PCP_FROM, PCP_TO);
}

static void pcpFrame(uint32_t frame)
{
    if (!pcpCounts)
        return;
    if (frame == PCP_FROM)
        pcpOn = true;
    if (frame != PCP_TO)
        return;
    pcpOn = false;
    const uint32_t total = pcpTotal, min = total / 2000 + 1;
    printf("pcp total %lu other %lu\n", (unsigned long)total, (unsigned long)pcpOther);
    for (uint32_t i = 0; i < PCP_BUCKETS; i++)
    {
        if (pcpCounts[i] < min)
            continue;
        const uint32_t at = i << 5;
        const uint32_t addr = at < PCP_SRAM_SIZE ? 0x20000000u + at : 0x10000000u + (at - PCP_SRAM_SIZE);
        printf("pcp %08lx %lu\n", (unsigned long)addr, (unsigned long)pcpCounts[i]);
    }
    printf("pcp end\n");
}
#endif
#endif // NG_FRAME_STATS

#if NG_FRAME_STATS || NG_DIAG_BLACK
// The stats go out through a ring (in PSRAM) that is drained to the UART a
// few characters at a time (statsDrain(), while rows wait and after each
// frame): printf blocks until the text is sent, about 100 ms for a report at
// 115200 baud, which the sound would not survive.
#define OUT_RING 8192
static char *outRing;
static uint32_t outHead, outTail; // written at outHead, sent from outTail

static void sout(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void sout(const char *fmt, ...)
{
    if (!outRing)
        outRing = (char *)Frens::f_malloc(OUT_RING);
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 1)
        n = (int)sizeof(line) - 1;
    for (int i = 0; i < n && outRing; i++)
    {
        if (outHead - outTail >= OUT_RING)
            break; // full: the rest is lost
        outRing[outHead++ % OUT_RING] = line[i];
    }
}

static void __not_in_flash_func(statsDrain)()
{
#if defined(PICO_DEFAULT_UART)
    uart_inst_t *const u = uart_get_instance(PICO_DEFAULT_UART);
    while (outTail != outHead && uart_is_writable(u))
    {
        const char c = outRing[outTail % OUT_RING];
        if (c == '\n')
        {
            // as stdio sends it
            static bool cr = false;
            if (!cr)
            {
                uart_get_hw(u)->dr = '\r';
                cr = true;
                continue;
            }
            cr = false;
        }
        uart_get_hw(u)->dr = (uint8_t)c;
        outTail++;
    }
#else
    while (outTail != outHead)
        putchar(outRing[outTail++ % OUT_RING]);
#endif
}
#endif // NG_FRAME_STATS || NG_DIAG_BLACK

#if NG_DIAG_BLACK
// Diagnosis of a black picture in play (CMake NG_DIAG_BLACK): every frame
// the picture is sampled (every 8th row, every 2nd pixel); a run of frames
// that are nearly all dark is logged at its start, with the colours in use,
// the palette RAM of the bank shown, the drawing's counters and the samples'
// reading, and at its end; once a second, the sample blocks read.
static uint16_t *diagPal; // the palette RAM (main())

static uint32_t diagNonzero(const uint16_t *w, int n, uint16_t mask)
{
    uint32_t k = 0;
    for (int i = 0; i < n; i++)
        k += (w[i] & mask) != 0;
    return k;
}

static void diagFrame()
{
    static uint32_t frame = 0, runStart = 0, lastSecond = 0, darkRun = 0, litRun = 0;
    static uint32_t rowsLast = 0, listedLast = 0;
    static ng_vcache_stats_t vcLast;
    static uint32_t errLast = 0;
    frame++;
    const ng_stats_t *s = ng_stats();
    const uint32_t rows = s->c_rows - rowsLast, listed = s->listed - listedLast;
    rowsLast = s->c_rows;
    listedLast = s->listed;
    uint32_t total = 0, dark = 0;
    for (int y = 4; y < NG_H; y += 8)
    {
        const uint16_t *r = fbLine(PIC_Y + y);
        for (int x = 8; x < NG_W - 8; x += 2)
        {
            total++;
            dark += (r[x] & 0x7bde) == 0; // each of r, g, b at most 1 of 31
        }
    }
    const bool black = dark * 100 >= total * 97;
    const ng_vcache_stats_t *vc = ng_vcache_stats();
    const uint32_t errs = sdstream_stats()->errors;
    if (black)
    {
        litRun = 0;
        if (++darkRun == 1)
        {
            runStart = frame;
            const unsigned latch = ng_debug_latch();
            const uint16_t *pens = ng_debug_pens();
            const uint16_t *pal = diagPal ? diagPal + ((latch & 0x80) ? 0x1000 : 0) : nullptr;
            sout("black from frame %lu (%lu.%02lu s): dark %lu%%, rows %lu listed %lu, latch %02x, pens lit %lu/4096 "
                 "backdrop %04x, palette RAM nonzero %lu/4096, 68000 pc %06lx; samples read %lu missed %lu errors %lu\n",
                 (unsigned long)frame, (unsigned long)(time_us_32() / 1000000), (unsigned long)(time_us_32() / 10000 % 100),
                 (unsigned long)(dark * 100 / total), (unsigned long)rows, (unsigned long)listed, latch,
                 (unsigned long)diagNonzero(pens, 0x1000, 0x7bde), (unsigned)pens[0xfff],
                 (unsigned long)(pal ? diagNonzero(pal, 0x1000, 0xffff) : 0), (unsigned long)ng_m68k_pc(),
                 (unsigned long)vc->read, (unsigned long)vc->misses, (unsigned long)errs);
        }
    }
    else if (darkRun && ++litRun == 1)
    {
        sout("black ended at frame %lu after %lu frames; rows %lu, pens lit %lu/4096\n", (unsigned long)frame,
             (unsigned long)(frame - runStart), (unsigned long)rows,
             (unsigned long)diagNonzero(ng_debug_pens(), 0x1000, 0x7bde));
        darkRun = 0;
    }
    if (frame - lastSecond >= 60)
    {
        lastSecond = frame;
        if (vc->read != vcLast.read || vc->misses != vcLast.misses || errs != errLast)
            sout("frame %lu: samples read +%lu, missed +%lu blocks, failed +%lu, card errors +%lu\n",
                 (unsigned long)frame, (unsigned long)(vc->read - vcLast.read),
                 (unsigned long)(vc->miss_runs - vcLast.miss_runs), (unsigned long)(vc->failed - vcLast.failed),
                 (unsigned long)(errs - errLast));
        vcLast = *vc;
        errLast = errs;
    }
}
#endif
#if NG_FRAME_STATS

// x frames in us microseconds, as frames a second with two decimals
static void printRate(const char *what, uint32_t x, uint64_t us)
{
    const uint32_t r = us ? (uint32_t)(((uint64_t)x * 100000000ull + us / 2) / us) : 0;
    sout("%s %lu.%02lu", what, (unsigned long)(r / 100), (unsigned long)(r % 100));
}

// The board's run against the host harness's (ng_host --state-hash): the
// machine's state every 60th frame from power on (ng_state_crc()), without
// input.
static uint32_t frameCount = 0;

// the last window's figures, while its report is printed (reportStep())
static struct
{
    Stats st;
    uint64_t us;
    uint32_t underrunsEnd, disp, mhz, prof[4], m68kSpins, z80Spins, pc68k, pcZ80;
    uint32_t synthAvg, synthMax, synthN, nDry, dryDrops, topUpGapMax, fetchWaits, vlogFull, vlogMax, vramSame;
    DryEv dry[6];
    uint32_t pushed, cushion, bufMin, bufMax, bufAvg, lenAvg100, diMin, diMax, rms, logDropped;
    ng_vcache_stats_t vc;  // the samples streamed: the window's
    sdstream_stats_t sd;
    ng_cpager_stats_t cp;  // the graphics paged: the window's
    uint32_t cpHolds, cpHoldUs, cpHoldMaxUs, cpGaveUp, cpFailed, cpPages, cpUndrawn;
    uint32_t c1Row, c1Hdmi, c1Task, c1Out;
    int step; // the next line, 0: none
} rep;
static ng_vcache_stats_t vcLast;
static sdstream_stats_t sdLast;
static ng_cpager_stats_t cpLast;
static uint32_t cpHoldsLast, cpHoldUsLast, cpGaveUpLast, cpFailedLast, cpUndrawnLast;
static void reportStep();

static void statsFrame(uint32_t work)
{
    if (stats.t0 == 0)
        statsWindowStart();
    {
        // this frame's parts
        const uint32_t mhz = clock_get_hz(clk_sys) / 1000000;
        uint32_t d[4];
        for (int i = 0; i < 4; i++)
        {
            d[i] = (ng_prof[i] - stats.prof_frame[i]) / mhz;
            stats.prof_frame[i] = ng_prof[i];
        }
        const uint32_t rows = ng_stats()->c_rows;
        const int kd = drawing ? 1 : 0;
        const uint32_t parts = drawOnCore1 ? d[NG_PROF_Z80] : d[NG_PROF_DRAW] + d[NG_PROF_LIST] + d[NG_PROF_Z80];
        stats.k_n[kd]++;
        stats.k_work[kd] += work;
        stats.k_rest[kd] += work > parts ? work - parts : 0;
        stats.k_fix[kd] += d[NG_PROF_FIX];
        const uint32_t acc = xip_ctrl_hw->ctr_acc, hit = xip_ctrl_hw->ctr_hit;
        stats.k_acc[kd] += acc;
        stats.k_miss[kd] += acc - hit;
        stats.k_rows[kd] += rows - stats.rows_frame;
        stats.rows_frame = rows;
        const uint32_t listed = ng_stats()->listed;
        stats.k_listed[kd] += listed - stats.listed_frame;
        stats.listed_frame = listed;
    }
    stats.frames++;
    stats.work_sum += work;
    if (work > stats.work_max)
        stats.work_max = work;
    stats.hist[work / 500 < 63 ? work / 500 : 63]++;
    stats.wait_sum += rowWaitUs;
    stats.idle_sum += waitIdleUs;
    waitIdleUs = 0;
    if (drawing)
        stats.drawn++;
    if (rowTorn)
        stats.torn_frames++;
    rowTorn = false;
    if (stats.frames == 60)
        stats.underruns60 = hstx_di_queue_get_underrun_count();

    // ng_host --state-hash prints frame frameCount - 1's
    frameCount++;
#if NG_PC_PROFILE
    pcpFrame(frameCount);
#endif
    if (frameCount % 60 == 0 && frameCount <= 3600)
        sout("frame %lu state crc %08lx\n", (unsigned long)(frameCount - 1), (unsigned long)ng_state_crc());

    if (rep.step)
        reportStep(); // a line of the last window's report a frame
    if (stats.frames < 300)
        return;
    // the window's figures, kept for the report, which is printed a line a
    // frame (formatting it at once took ~14 ms of core0: a frame's sound late)
    rep.st = stats;
    rep.us = Frens::time_us() - stats.t0;
    rep.underrunsEnd = hstx_di_queue_get_underrun_count();
    rep.disp = displayFrameCounter() - stats.disp0;
    rep.mhz = clock_get_hz(clk_sys) / 1000000;
    for (int i = 0; i < 4; i++)
        rep.prof[i] = ng_prof[i] - stats.prof0[i];
    {
        const ng_stats_t *s = ng_stats();
        rep.m68kSpins = s->m68k_spins - stats.m68k_spins;
        rep.fetchWaits = s->fetch_waits - stats.fetch_waits;
        rep.vlogFull = s->vlog_full - stats.vlog_full;
        rep.vlogMax = s->vlog_max;
        rep.vramSame = s->vram_same - stats.vram_same;
        rep.z80Spins = s->z80_spins - stats.z80_spins;
    }
    rep.pc68k = ng_m68k_pc();
    rep.pcZ80 = ng_z80_pc();
    {
        // core1's counters, read as they are (a window's figures, roughly)
        const ng_vcache_stats_t v = *ng_vcache_stats();
        const sdstream_stats_t d = *sdstream_stats();
        rep.vc.misses = v.misses - vcLast.misses;
        rep.vc.miss_runs = v.miss_runs - vcLast.miss_runs;
        rep.vc.asked = v.asked - vcLast.asked;
        rep.vc.read = v.read - vcLast.read;
        rep.vc.failed = v.failed - vcLast.failed;
        rep.vc.dropped = v.dropped - vcLast.dropped;
        rep.vc.queue_max = v.queue_max;
        rep.sd.blocks = d.blocks - sdLast.blocks;
        rep.sd.commands = d.commands - sdLast.commands;
        rep.sd.continued = d.continued - sdLast.continued;
        rep.sd.errors = d.errors - sdLast.errors;
        rep.sd.poll_us = d.poll_us - sdLast.poll_us;
        rep.sd.poll_us_max = d.poll_us_max;
        rep.cpPages = d.cpages - sdLast.cpages;
        rep.sd.cjobs = d.cjobs - sdLast.cjobs;
        rep.sd.cwait_us = d.cwait_us - sdLast.cwait_us;
        rep.sd.crun_us = d.crun_us - sdLast.crun_us;
        rep.sd.cacc_n = d.cacc_n - sdLast.cacc_n;
        rep.sd.cacc_us = d.cacc_us - sdLast.cacc_us;
        rep.sd.cwait_max = d.cwait_max;
        rep.sd.crun_max = d.crun_max;
        rep.sd.cacc_max = d.cacc_max;
        rep.sd.gap_max = d.gap_max;
        rep.sd.cqueue_us = d.cqueue_us - sdLast.cqueue_us;
        rep.sd.cnotice_us = d.cnotice_us - sdLast.cnotice_us;
        rep.sd.cnotice_max = d.cnotice_max;
        sdstream_stats_reset_max();
        vcLast = v;
        sdLast = d;
        // the pager's (core0's)
        const ng_cpager_stats_t c = *ng_cpager_stats();
        rep.cp.asked_must = c.asked_must - cpLast.asked_must;
        rep.cp.asked_ahead = c.asked_ahead - cpLast.asked_ahead;
        rep.cp.asked_popin = c.asked_popin - cpLast.asked_popin;
        rep.cp.read = c.read - cpLast.read;
        rep.cp.popin_rows = c.popin_rows - cpLast.popin_rows;
        rep.cp.popin_frames = c.popin_frames - cpLast.popin_frames;
        rep.cp.evicted = c.evicted - cpLast.evicted;
        rep.cp.dropped = c.dropped - cpLast.dropped;
        rep.cp.no_slot = c.no_slot - cpLast.no_slot;
        rep.cp.used_pages = c.used_pages;
        rep.cp.queue_max = c.queue_max;
        cpLast = c;
        rep.cpHolds = cpst.holds - cpHoldsLast;
        rep.cpHoldUs = cpst.holdUs - cpHoldUsLast;
        rep.cpHoldMaxUs = cpst.holdMaxUs;
        rep.cpGaveUp = cpst.gaveUp - cpGaveUpLast;
        rep.cpFailed = cpst.failed - cpFailedLast;
        rep.cpUndrawn = cpst.undrawn - cpUndrawnLast;
        cpUndrawnLast = cpst.undrawn;
        cpHoldsLast = cpst.holds;
        cpHoldUsLast = cpst.holdUs;
        cpGaveUpLast = cpst.gaveUp;
        cpFailedLast = cpst.failed;
        cpst.holdMaxUs = 0;
    }
    rep.synthAvg = synthFrames ? synthUsSum / synthFrames : 0;
    rep.synthMax = synthUsMax;
    rep.c1Row = c1RowMax;
    rep.c1Hdmi = c1HdmiMax;
    rep.c1Task = c1TaskMax;
    rep.c1Out = c1OutMax;
    c1RowMax = c1HdmiMax = c1TaskMax = c1OutMax = 0;
    rep.synthN = synthFrames;
    rep.nDry = nDry;
    for (int i = 0; i < 6; i++)
        rep.dry[i] = dryEv[i];
    rep.dryDrops = dryDrops;
    rep.topUpGapMax = topUpGapMax;
    rep.pushed = pushedSamples;
    rep.cushion = cushionSamples;
    rep.bufMin = bufMin == UINT32_MAX ? 0 : bufMin;
    rep.bufMax = bufMax;
    rep.bufAvg = bufN ? bufSum / bufN : 0;
    rep.lenAvg100 = bufN ? (uint32_t)((uint64_t)lenSum * 100 / bufN) : 0;
    rep.diMin = diLevelMin;
    rep.diMax = diLevelMax;
    rep.rms = audioN ? (uint32_t)__builtin_sqrt((double)audioSq / audioN) : 0;
    rep.logDropped = logDropped;
    nDry = 0;
    dryDrops = 0;
    topUpGapMax = 0;
    pushedSamples = 0;
    cushionSamples = 0;
    bufMin = UINT32_MAX;
    bufMax = 0;
    bufSum = 0;
    bufN = 0;
    lenSum = 0;
    diLevelMin = UINT32_MAX;
    diLevelMax = 0;
    audioSq = 0;
    audioN = 0;
    rep.step = 1;
    statsWindowStart();
}

static void reportStep()
{
    const Stats &st = rep.st;
    const uint32_t f = st.frames, mhz = rep.mhz;
    const uint64_t us = rep.us;
    switch (rep.step++)
    {
    case 1:
        printRate("frame rate: game", f, us);
        printRate(", drawn", st.drawn, us);
        printRate(", display", rep.disp, us);
        sout(" fps; late %lu, display frames dropped %lu, torn rows %lu in %lu frames, least slack %ld us\n",
             (unsigned long)st.late, (unsigned long)st.dropped, (unsigned long)st.torn_rows,
             (unsigned long)st.torn_frames, (long)st.slack_min);
        break;
    case 2:
    {
        // the work's 99th percentile
        uint32_t acc = 0, p50 = 0, p99 = 0;
        for (int i = 0; i < 64; i++)
        {
            acc += st.hist[i];
            if (!p50 && acc * 2 >= f)
                p50 = (uint32_t)(i + 1) * 500;
            if (!p99 && acc * 100 >= f * 99)
                p99 = (uint32_t)(i + 1) * 500;
        }
        sout("  core0 work us a frame: avg %lu, p50 < %lu, p99 < %lu, max %lu; waits for the display avg %lu (%lu of it with no row due)\n",
             (unsigned long)(st.work_sum / f), (unsigned long)p50, (unsigned long)p99, (unsigned long)st.work_max,
             (unsigned long)(st.wait_sum / f), (unsigned long)(st.idle_sum / f));
        break;
    }
    case 3:
    {
        const uint32_t pd = rep.prof[NG_PROF_DRAW] / mhz, pl = rep.prof[NG_PROF_LIST] / mhz,
                       pz = rep.prof[NG_PROF_Z80] / mhz;
        const uint32_t wavg = st.work_sum / f;
        const uint32_t core0parts = drawOnCore1 ? pz / f : (pd + pl + pz) / f;
        sout("  parts us a frame: rows %lu, sprite lists %lu%s, Z80 %lu, 68000 and the rest %lu\n",
             (unsigned long)(pd / f), (unsigned long)(pl / f), drawOnCore1 ? " (on the cores)" : "",
             (unsigned long)(pz / f), (unsigned long)(wavg > core0parts ? wavg - core0parts : 0));
        break;
    }
    case 4:
    case 5:
    {
        const int kd = rep.step == 5 ? 1 : 0; // drawn first (step was 4)
        const uint32_t n = st.k_n[kd] ? st.k_n[kd] : 1;
        sout("  %s frames %lu: work avg %lu us, 68000 and the rest %lu, fix layer %lu; cache %lu accesses %lu misses, "
             "sprite rows %lu of %lu listed a frame\n",
             kd ? "drawn" : "not drawn", (unsigned long)st.k_n[kd], (unsigned long)(st.k_work[kd] / n),
             (unsigned long)(st.k_rest[kd] / n), (unsigned long)(st.k_fix[kd] / n),
             (unsigned long)(st.k_acc[kd] / n), (unsigned long)(st.k_miss[kd] / n),
             (unsigned long)(st.k_rows[kd] / n), (unsigned long)(st.k_listed[kd] / n));
        break;
    }
    case 6:
        sout("  core1 synthesis us a frame: avg %lu, max %lu (%lu frames); spins 68000 %lu Z80 %lu; pc %06lx/%04lx; "
             "fetch waits %lu; vram log max %lu, full %lu, unchanged writes left out %lu\n",
             (unsigned long)rep.synthAvg, (unsigned long)rep.synthMax, (unsigned long)rep.synthN,
             (unsigned long)rep.m68kSpins, (unsigned long)rep.z80Spins, (unsigned long)rep.pc68k,
             (unsigned long)rep.pcZ80, (unsigned long)rep.fetchWaits, (unsigned long)rep.vlogMax,
             (unsigned long)rep.vlogFull, (unsigned long)rep.vramSame);
        break;
    case 7:
        for (uint32_t i = 0; i < st.nLate; i++)
            sout("  late: %lu us into its display frame; the frame before ran to %lu us into its own, sound %lu us, "
                 "then %lu us\n",
                 (unsigned long)st.lateEv[i].since, (unsigned long)st.lateEv[i].prevEnd,
                 (unsigned long)st.lateEv[i].prevSound, (unsigned long)st.lateEv[i].between);
        break;
    case 8:
        sout("  hdmi dry: %lu times, core1 dropped %lu frames, longest between top-ups %lu us\n",
             (unsigned long)rep.nDry, (unsigned long)rep.dryDrops, (unsigned long)rep.topUpGapMax);
        break;
    case 9:
        for (uint32_t i = 0; i < rep.nDry && i < 6; i++)
            sout("    dry: %lu us after the top-up before; %lu frames to make, %lu made; %lu us after core0's post\n",
                 (unsigned long)rep.dry[i].gap, (unsigned long)rep.dry[i].backlog, (unsigned long)rep.dry[i].ready,
                 (unsigned long)rep.dry[i].sincePost);
        break;
    case 11:
        if (vstreamOn)
            sout("  samples streamed: %lu blocks asked, %lu read (%lu commands, %lu read on), %lu failed, %lu dropped, "
                 "queue max %lu; missed %lu blocks (%lu bytes silent); reader %lu us (max %lu in a call); "
                 "last failure: state %lu, %03lx at sector %lu\n",
                 (unsigned long)rep.vc.asked, (unsigned long)rep.vc.read, (unsigned long)rep.sd.commands,
                 (unsigned long)rep.sd.continued, (unsigned long)rep.vc.failed, (unsigned long)rep.vc.dropped,
                 (unsigned long)rep.vc.queue_max, (unsigned long)rep.vc.miss_runs, (unsigned long)rep.vc.misses,
                 (unsigned long)rep.sd.poll_us, (unsigned long)rep.sd.poll_us_max,
                 (unsigned long)sdstream_stats()->fail_state, (unsigned long)sdstream_stats()->fail_byte,
                 (unsigned long)sdstream_stats()->fail_sector);
        if (cpagerOn)
            sout("  graphics paged: %lu holds, %lu us held (longest %lu us), %lu given up, %lu frames not drawn after one; pages asked %lu (picture) "
                 "%lu (margin) %lu (pop-in), read %lu (reader %lu), failed %lu; pop-in %lu rows in %lu frames; "
                 "evicted %lu, dropped %lu, no slot %lu, queue max %lu, distinct pages %lu\n",
                 (unsigned long)rep.cpHolds, (unsigned long)rep.cpHoldUs, (unsigned long)rep.cpHoldMaxUs,
                 (unsigned long)rep.cpGaveUp, (unsigned long)rep.cpUndrawn, (unsigned long)rep.cp.asked_must,
                 (unsigned long)rep.cp.asked_ahead,
                 (unsigned long)rep.cp.asked_popin, (unsigned long)rep.cp.read, (unsigned long)rep.cpPages,
                 (unsigned long)rep.cpFailed, (unsigned long)rep.cp.popin_rows, (unsigned long)rep.cp.popin_frames,
                 (unsigned long)rep.cp.evicted, (unsigned long)rep.cp.dropped, (unsigned long)rep.cp.no_slot,
                 (unsigned long)rep.cp.queue_max, (unsigned long)rep.cp.used_pages);
        if (cpagerOn && rep.sd.cjobs)
            sout("  pages' reads: %lu, waited %lu us (max %lu) before the reader took them, read in %lu us (max %lu); "
                 "card answered a command in %lu us (max %lu, %lu commands); longest gap between core1's polls %lu us\n",
                 (unsigned long)rep.sd.cjobs, (unsigned long)(rep.sd.cwait_us / rep.sd.cjobs),
                 (unsigned long)rep.sd.cwait_max, (unsigned long)(rep.sd.crun_us / rep.sd.cjobs),
                 (unsigned long)rep.sd.crun_max,
                 (unsigned long)(rep.sd.cacc_n ? rep.sd.cacc_us / rep.sd.cacc_n : 0), (unsigned long)rep.sd.cacc_max,
                 (unsigned long)rep.sd.cacc_n, (unsigned long)rep.sd.gap_max);
        if (cpagerOn)
            sout("  core1 longest: row %lu us, hdmi top-up %lu us, sound task %lu us, outside it %lu us\n",
                 (unsigned long)rep.c1Row, (unsigned long)rep.c1Hdmi, (unsigned long)rep.c1Task,
                 (unsigned long)rep.c1Out);
        {
            // the first blocks read, to compare with the file (once)
            static uint32_t shown = 0;
            const sdstream_stats_t *s = sdstream_stats();
            if (vstreamOn && s->nchk > shown && s->nchk == SDSTREAM_CHECKS)
            {
                shown = s->nchk;
                sout("  samples check:");
                for (uint32_t i = 0; i < s->nchk; i++)
                    sout(" %lu:%08lx", (unsigned long)s->chk[i][0], (unsigned long)s->chk[i][1]);
                sout("\n");
            }
        }
        break;
    case 10:
        sout("  hdmi pushed %lu samples + %lu silence (display frames x 735 = %lu); buffered at a frame's start: "
             "min %lu max %lu avg %lu samples; frame length avg %lu.%02lu\n",
             (unsigned long)rep.pushed, (unsigned long)rep.cushion, (unsigned long)(rep.disp * SAMPLES_PER_FRAME),
             (unsigned long)rep.bufMin, (unsigned long)rep.bufMax, (unsigned long)rep.bufAvg,
             (unsigned long)(rep.lenAvg100 / 100), (unsigned long)(rep.lenAvg100 % 100));
        break;
    default:
        sout("  hdmi audio: %lu underruns (%lu after the first second), queue at a push min %lu max %lu; "
             "audio rms %lu; log writes dropped %lu\n",
             (unsigned long)(rep.underrunsEnd - st.underruns0), (unsigned long)(rep.underrunsEnd - st.underruns60),
             (unsigned long)rep.diMin, (unsigned long)rep.diMax, (unsigned long)rep.rms,
             (unsigned long)rep.logDropped);
        rep.step = 0;
        break;
    }
}
#endif

// ---------------------------------------------------------------------------
// Input
// ---------------------------------------------------------------------------

// One GPIO port's pad in io::GamePadState button bits; see pico-outrun's
// nespadGameBits() for why the pad type is read as "SNES or not".
static uint32_t nespadGameBits(uint16_t n, uint8_t type)
{
    typedef io::GamePadState::Button B;
    uint32_t b = 0;
    if (n & (1u << 2)) b |= B::SELECT;
    if (n & (1u << 3)) b |= B::START;
    if (n & (1u << 4)) b |= B::UP;
    if (n & (1u << 5)) b |= B::DOWN;
    if (n & (1u << 6)) b |= B::LEFT;
    if (n & (1u << 7)) b |= B::RIGHT;
    if (type != NESPAD_TYPE_SNES)
    {
        if (n & (1u << 0)) b |= B::A;
        if (n & (1u << 1)) b |= B::B;
    }
    else
    {
        if (n & (1u << 0)) b |= B::B;
        if (n & (1u << 1)) b |= B::Y;
        if (n & (1u << 8)) b |= B::A;
        if (n & (1u << 9)) b |= B::X;
        if (n & (1u << 10)) b |= B::L;
        if (n & (1u << 11)) b |= B::R;
    }
    return b;
}

// The two players' controllers, as io::GamePadState buttons. Player 1: the
// first USB pad, the first GPIO pad and the Wii pad; player 2: the second
// USB pad and the second GPIO pad. A GPIO pad that is a NES controller (two
// buttons) also in nes1/nes2, whose buttons the game gets differently
// (ngPlayer()).
static void readPads(uint16_t wii, uint32_t *p1, uint32_t *p2, uint32_t *nes1, uint32_t *nes2)
{
    typedef io::GamePadState::Button B;
    uint32_t a = 0, b = 0;
    *nes1 = *nes2 = 0;
    auto &gp = io::getCurrentGamePadState(0);
    if (gp.connected)
        a |= gp.buttons;
    auto &gp2 = io::getCurrentGamePadState(1);
    if (gp2.connected)
        b |= gp2.buttons;
#if NES_PIN_CLK != -1
    const uint32_t g1 = nespadGameBits(nespad_states_ext[0], nespad_padtype[0]);
    a |= g1;
    if (nespad_padtype[0] != NESPAD_TYPE_SNES)
        *nes1 = g1;
#endif
#if NES_PIN_CLK_1 != -1
    const uint32_t g2 = nespadGameBits(nespad_states_ext[1], nespad_padtype[1]);
    b |= g2;
    if (nespad_padtype[1] != NESPAD_TYPE_SNES)
        *nes2 = g2;
#endif
    if (wii & (1u << 0)) a |= B::A;
    if (wii & (1u << 1)) a |= B::B;
    if (wii & (1u << 2)) a |= B::SELECT;
    if (wii & (1u << 3)) a |= B::START;
    if (wii & (1u << 4)) a |= B::UP;
    if (wii & (1u << 5)) a |= B::DOWN;
    if (wii & (1u << 6)) a |= B::LEFT;
    if (wii & (1u << 7)) a |= B::RIGHT;
    if (wii & (1u << 8)) a |= B::X;
    if (wii & (1u << 9)) a |= B::Y;
    if (wii & (1u << 10)) a |= B::L;
    if (wii & (1u << 11)) a |= B::R;
    *p1 = a;
    *p2 = b;
}

// A controller's buttons as the Neo-Geo's. Four face buttons in the Neo
// Geo controller's layout: A on the left one (Y), B on the bottom one (B), C
// on the top one (X) and D on the right one (A). A NES controller's two (nes, the
// buttons that are its): B and A, left and right, are A and B, the ones
// the games use most.
static uint32_t ngPlayer(uint32_t b, uint32_t nes)
{
    typedef io::GamePadState::Button B;
    uint32_t p = 0;
    if (b & B::UP) p |= NG_IN_UP;
    if (b & B::DOWN) p |= NG_IN_DOWN;
    if (b & B::LEFT) p |= NG_IN_LEFT;
    if (b & B::RIGHT) p |= NG_IN_RIGHT;
    const uint32_t four = b & ~(nes & (uint32_t)(B::A | B::B));
    if (four & B::Y) p |= NG_IN_A;
    if (four & B::B) p |= NG_IN_B;
    if (four & B::X) p |= NG_IN_C;
    if (four & B::A) p |= NG_IN_D;
    if (nes & B::B) p |= NG_IN_A;
    if (nes & B::A) p |= NG_IN_B;
    return p;
}

// The pads as the machine's inputs. SELECT is the AES's select button when
// pressed and let go alone (a short press is passed on); with another
// button it is a modifier: SELECT+START opens the settings menu, SELECT+A
// toggles the frame rate. Neither reaches the game.
#define SELECT_FRAMES 6
static uint32_t padsPrev = 0, padsPrev2 = 0;
static bool selectUsed = false, selectUsed2 = false;
static int selectHold = 0, selectHold2 = 0;
static bool padsWaitRelease = false;

#if (NG_FRAME_STATS || NG_FPS_LOG) && NG_AUTOPLAY
// The buttons hosttest/ng_host --start 1800 --play 1900 presses in frame f
// (its state CRCs are then the board's).
static uint32_t autoplayKeys(uint32_t f)
{
    uint32_t in = 0;
    if (f >= 1800 && f < 1806)
        in |= NG_IN_START1;
    if (f >= 1900)
    {
        const uint32_t p = f - 1900;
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
    return in;
}

// A disc's (the frames counted from its start, cdLoad.frame): START every
// 150 frames from frame 1500 to 4500, through the title and the menus (the
// UniBIOS loads most games in 10 to 25 s), and play as above from 1500.
// At frame 9000 the machine is turned off and on with the loads twice as
// fast (NG_CD_LOAD_SPEED 1), for the BIOS's first load again, and the same
// again from there.
static uint32_t autoplayKeysCd()
{
    uint32_t f = cdLoad.frame;
#if NG_AUTOPLAY_CYCLE
    // a long run: from 9000 on, every 9000 frames as frames 9000 to 17999
    // (the machine off and on, the same presses again: no game reaches its
    // end and its save prompts)
    if (f > 9000)
        f = 9000 + f % 9000;
#endif
    if (f == 9000 && NG_CD_LOAD_SPEED == 1)
    {
#if NG_AUTOPLAY_X1
        // (the loads stay at the drive's speed)
        cdNote("autoplay: the machine turned off and on\n");
#else
        ng_cd_set_load_speed(2);
        cdNote("autoplay: the machine turned off and on, loads x2\n");
#endif
        uniPowerCycle = true;
    }
    if (f >= 9000 && NG_CD_LOAD_SPEED == 1)
        f -= 9000;
    uint32_t in = 0;
    if (f >= 1500 && f < 4500 && f % 150 < 6)
        in |= NG_IN_START1;
    if (f >= 1500)
    {
        const uint32_t p = f - 1500;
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
    return in;
}
#endif

#if NG_AUTOPLAY && defined(NG_FORCE_DISC) && NG_FPS_LOG && !NG_FRAME_STATS
// the tour's next game, once the one running has had its frames; whether
// it was started
static bool tourNext()
{
    if (tourAt >= 64 || (cdOn ? cdLoad.frame < NG_TOUR_FRAMES : frameCount < NG_TOUR_CART_FRAMES))
        return false;
    int g = -1;
    while (g < 0 && tourAt < 64)
        if ((g = tourGame(++tourAt)) == -1)
            tourAt = 64; // the list's end: the last goes on
    if (g < 0)
    {
        cdNote("tour: done\n");
        return false;
    }
    cdNote("tour %d: %s (%s)\n", tourAt, gameTitle(g), gameSet(g));
    watchdog_hw->scratch[2] = TOUR_MARK | (uint32_t)tourAt; // (kept when the start restarts the board)
    waitSound();
    holdCore1(true);
    freePsramRegions();
    holdCore1(false);
    frameCount = 0; // (the cartridges' autoplay counts from here)
    startGame(g);
    // the frame rate's windows from the game's start
    fpsl = {};
    fpsl.holds0 = cpst.holds;
    fpsl.holdUs0 = cpst.holdUs;
    fpsl.undrawn0 = cpst.undrawn;
    fpsl.underruns0 = hstx_di_queue_get_underrun_count();
    lastFrameUs = Frens::time_us();
    return true;
}
#endif

static uint32_t mapPads(uint32_t a, uint32_t b, uint32_t nesA, uint32_t nesB, int *settingsCombo, int *fpsToggle)
{
    typedef io::GamePadState::Button B;
    const uint32_t combo = B::SELECT | B::START;
    *settingsCombo = (a & combo) == combo && (padsPrev & combo) != combo;
    *fpsToggle = (a & B::SELECT) && (a & B::A) && !(padsPrev & B::A);
    if (a & B::SELECT)
    {
        if (a & ~(uint32_t)B::SELECT)
            selectUsed = true;
    }
    else if (padsPrev & B::SELECT)
    {
        if (!selectUsed)
            selectHold = SELECT_FRAMES;
        selectUsed = false;
    }
    if (b & B::SELECT)
    {
        if (b & ~(uint32_t)B::SELECT)
            selectUsed2 = true;
    }
    else if (padsPrev2 & B::SELECT)
    {
        if (!selectUsed2)
            selectHold2 = SELECT_FRAMES;
        selectUsed2 = false;
    }
    padsPrev = a;
    padsPrev2 = b;
    if (padsWaitRelease)
    {
        padsWaitRelease = (a | b) != 0;
        selectHold = selectHold2 = 0;
        return 0;
    }
    uint32_t in = 0;
    if (selectHold > 0)
    {
        selectHold--;
        in |= NG_IN_SELECT1;
    }
    if (selectHold2 > 0)
    {
        selectHold2--;
        in |= NG_IN_SELECT2;
    }
    if (a & B::SELECT)
        return in; // a modifier combination, not game input
    if (b & B::SELECT)
        b = 0;
    if (a & B::START)
        in |= NG_IN_START1;
    if (b & B::START)
        in |= NG_IN_START2;
    return in | ngPlayer(a, nesA) | NG_IN_P2(ngPlayer(b, nesB));
}

// ---------------------------------------------------------------------------
// Wii Classic controller (I2C): started here before the game and retried
// about once a second while no pad answers. From pico-mooncresta.
// ---------------------------------------------------------------------------
#if WII_PIN_SDA >= 0 and WII_PIN_SCL >= 0
static void wiipadPoll()
{
    static int frames = 0;
    if (wiipad_is_connected() || ++frames < 60)
        return;
    frames = 0;
    wiipad_begin();
}
#endif

// ---------------------------------------------------------------------------
// Once per frame
// ---------------------------------------------------------------------------

// SELECT pressed and let go alone (in: mapPads()'s NG_IN_SELECT for a few
// frames): the next view, the game played last selected when it is in it
// (else the view's first), the view kept in NEOGEO.CFG
static void chooserFrame(uint32_t a, uint32_t in)
{
    static bool selectPrev = false;
    const bool select = (in & (NG_IN_SELECT1 | NG_IN_SELECT2)) != 0;
    if (select && !selectPrev && viewsOn())
    {
        listView = (listView + 1) % VIEWS;
        viewHeader();
        carouselBegin(carousel, readLastGame());
        writeConfig();
    }
    selectPrev = select;
    const int g = carouselFrame(carousel, carouselButtons(a));
    if (g >= 0)
    {
        picturesClose();
        startGame(g);
        return;
    }
    picturesRead();
}

#if NG_FPS_LOG && !NG_FRAME_STATS && NG_FORCE_RESYNC && HSTX && !FRENS_LCD
extern "C" void video_output_request_resync(void); // pico_hdmi (video_output.h)
#endif

#if NG_FPS_LOG && !NG_FRAME_STATS && NG_FB_CHECK
// The picture checked after each frame (NG_FB_CHECK, a measuring build): a
// row of one colour between two rows mostly of others (a stripe) counted; the
// picture at frame NG_FB_CHECK and the first frames with a stripe sent whole
// over the UART, its rows in base64 (the game waits meanwhile, ~17 s a
// picture), to compare with hosttest/ng_host's frames of the same number.
static uint32_t fbStripes, fbStripeFrames, fbSent, fbLastSent = ~0u, fbChecked;
static int fbRows[4], fbRowsN;
static char *fbB64; // a row's line (PSRAM)

static void fbSend(uint32_t frame)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!fbB64)
        fbB64 = (char *)psramAlloc(1024);
    if (!fbB64)
        return;
#if defined(PICO_DEFAULT_UART)
    // the line going out first, whole
    uart_inst_t *const uu = uart_get_instance(PICO_DEFAULT_UART);
    while (fplAt < fplLen)
    {
        while (!uart_is_writable(uu))
            tight_loop_contents();
        uart_get_hw(uu)->dr = (uint8_t)fplLine[fplAt++];
    }
#endif
    printf("fb begin %lu %d %d\n", (unsigned long)frame, NG_W, NG_H);
    for (int y = 0; y < NG_H; y++)
    {
        const uint8_t *p = (const uint8_t *)fbLine(PIC_Y + y);
        char *o = fbB64;
        for (int i = 0; i < NG_W * 2; i += 3)
        {
            const uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)(i + 1 < NG_W * 2 ? p[i + 1] : 0) << 8 |
                               (i + 2 < NG_W * 2 ? p[i + 2] : 0);
            *o++ = b64[v >> 18 & 63];
            *o++ = b64[v >> 12 & 63];
            *o++ = i + 1 < NG_W * 2 ? b64[v >> 6 & 63] : '=';
            *o++ = i + 2 < NG_W * 2 ? b64[v & 63] : '=';
        }
        *o = 0;
        printf("fb %lu %d %s\n", (unsigned long)frame, y, fbB64);
    }
    printf("fb end %lu\n", (unsigned long)frame);
}

static void fbCheckFrame()
{
    const uint32_t frame = cdOn ? cdLoad.frame : frameCount;
    if (!drawing)
        return; // (the picture before stays)
    fbChecked++;
    int found = 0;
    const uint16_t *prev = fbLine(PIC_Y), *row = fbLine(PIC_Y + 1);
    for (int y = 1; y < NG_H - 1; y++)
    {
        const uint16_t *next = fbLine(PIC_Y + y + 1);
        const uint16_t v = row[0];
        int x = 1;
        while (x < NG_W && row[x] == v)
            x++;
        if (x == NG_W)
        {
            int a = 0, b = 0;
            for (int i = 0; i < NG_W; i++)
            {
                a += prev[i] != v;
                b += next[i] != v;
            }
            if (a >= NG_W / 4 && b >= NG_W / 4)
            {
                found++;
                if (fbRowsN < 4)
                    fbRows[fbRowsN++] = y;
            }
        }
        prev = row;
        row = next;
    }
    fbStripes += (uint32_t)found;
    fbStripeFrames += found > 0;
    if ((frame == NG_FB_CHECK || (found && fbSent < 5 && (fbLastSent == ~0u || frame - fbLastSent >= 600))) &&
        frame != fbLastSent)
    {
        fbSend(frame);
        fbSent++;
        fbLastSent = frame;
    }
    if (frame % 300 == 150)
    {
        cdNote("fb check frame %lu: %lu stripes in %lu of %lu frames drawn (rows %d %d %d %d)\n",
               (unsigned long)frame, (unsigned long)fbStripes, (unsigned long)fbStripeFrames,
               (unsigned long)fbChecked, fbRowsN > 0 ? fbRows[0] : -1, fbRowsN > 1 ? fbRows[1] : -1,
               fbRowsN > 2 ? fbRows[2] : -1, fbRowsN > 3 ? fbRows[3] : -1);
        fbStripes = fbStripeFrames = fbChecked = 0;
        fbRowsN = 0;
    }
}
#endif

static void processPerFrame()
{
    if (state == State::Game)
        paceFrame(false);
    else
    {
        // the screens: a frame each, on the display's counter
        const uint32_t c = displayFrameCounter();
        while (displayFrameCounter() == c)
            pushHdmiDue();
        if (state == State::Chooser)
            carouselRender(carousel); // right after the pace, ahead of the scan-out
    }

    // The frame rate: the game's frames counted over a second.
    if (settings.flags.displayFrameRate)
    {
        static uint64_t fpsStart = 0;
        static uint32_t fpsFrames = 0;
        uint64_t now = Frens::time_us();
        lastFrameUs = now;
        if (fpsStart == 0 || now - fpsStart > 3000000)
        {
            fpsStart = now; /* first pass, or back from a menu */
            fpsFrames = 0;
        }
        else if (++fpsFrames, now - fpsStart >= 1000000)
        {
            fps = (uint32_t)(((uint64_t)fpsFrames * 1000000 + (now - fpsStart) / 2) / (now - fpsStart));
            fpsStart = now;
            fpsFrames = 0;
        }
    }

    Frens::pollHeadPhoneJack();

#if ENABLE_VU_METER
    // Fruit Jam Button 2 toggles the VU meter, as in the sibling emulators.
    if (isVUMeterToggleButtonPressed())
    {
        settings.flags.enableVUMeter = !settings.flags.enableVUMeter;
        FrensSettings::savesettings();
        turnOffAllLeds();
    }
#endif

    nespad_read_start();
    Frens::blinkLed((displayFrameCounter() >> 5) & 1);
    nespad_read_finish();

    tuh_task();
    uint16_t wii = 0;
#if WII_PIN_SDA >= 0 and WII_PIN_SCL >= 0
    wiipadPoll();
    wii = wiipad_read(); // boards without the Wii port do not link wiipad at all
#endif

    uint32_t a = 0, b = 0, nesA = 0, nesB = 0;
    readPads(wii, &a, &b, &nesA, &nesB);
    int settingsCombo = 0, fpsToggle = 0;
    uint32_t in = mapPads(a, b, nesA, nesB, &settingsCombo, &fpsToggle);
#if (NG_FRAME_STATS || NG_FPS_LOG) && NG_AUTOPLAY
    in |= cdOn ? autoplayKeysCd() : autoplayKeys(frameCount);
#endif
    if (fpsToggle)
        settings.flags.displayFrameRate = !settings.flags.displayFrameRate;
    if (settingsCombo)
        showSettings = true;

    if (showSettings)
    {
        showSettings = false;
        waitSound(); // core1 idle: Reset Game resets the machine from here
        if (state == State::Game)
        {
            memcardSave(); // Quit, USB drive mode or the power off after the menu: saved
            backupSave();
            bramSave();
        }
        g_settings_visibility = (state == State::Game && ngames > 1) ? g_settings_visibility_tm_quit
                                                                      : g_settings_visibility_tm;
        int rval = showSettingsMenu(true);

        // menu.cpp saves only down the SAVE path; `settings` only ever holds
        // committed values, so writing again can never persist a cancelled edit.
        FrensSettings::savesettings();
        Frens::applyScreenMode(settings.screenMode);
        Frens::setVolume(settings.volumeLevel);

        if (cfgChanged)
        {
            cfgChanged = false;
            writeConfig();
        }
        // The system or the MVS's BIOS changed: the BIOS loaded again and the
        // game started afresh on it (its data released first, as on Quit), or
        // the list shown again (without games the reboot below loads it)
        if (systemChanged && state != State::NoGames)
        {
            systemChanged = false;
            testRequested = false;
            const int g = (state == State::Game && rval != 3) ? running : -1;
            if (state == State::Game)
            {
                holdCore1(true);
                freePsramRegions();
                holdCore1(false);
            }
            picturesClose();
            biosOk = loadBios();
            if (g >= 0 && biosOk)
                startGame(g);
            else
                enterGames();
            padsWaitRelease = true;
            lastFrameUs = Frens::time_us();
            return;
        }
        systemChanged = false;
        if (testRequested)
        {
            testRequested = false;
            if (state == State::Game && mvsLoaded)
                testHold = 30; // half a second: the BIOS opens its menu
        }
        // Without a game there is nothing to return to. Reboot, so a game
        // just copied onto the card in USB drive mode is picked up.
        if (state == State::NoGames)
        {
            printf("Rebooting to look for the games again...\n");
            watchdog_reboot(0, 0, 0);
            while (true)
                tight_loop_contents();
        }
        if (state == State::Game)
        {
            if (rval == 3 && ngames > 1) // Quit game: back to the list
            {
                // the game's data out of PSRAM, as a game's start does: the
                // carousel's pictures need room there (Metal Slug X leaves
                // under 200 KB); core1 held meanwhile, as there
                holdCore1(true);
                freePsramRegions();
                holdCore1(false);
                enterChooser();
            }
            else
            {
                if (rval == 5) // Reset Game
                    ng_reset();
                screenClear(SCR_BG); // the menu drew over the whole screen
                paceFrame(true);
            }
        }
        else if (state == State::Chooser)
            carouselRedraw(); // the menu drew over the whole screen
        else if (state == State::Failed)
            enterGames();
        padsWaitRelease = true;
        lastFrameUs = Frens::time_us();
        return;
    }

    switch (state)
    {
    case State::Game:
    {
        const uint32_t t0 = time_us_32();
        rowWaitUs = 0;
#if NG_FRAME_STATS
        xip_ctrl_hw->ctr_acc = 0;
        xip_ctrl_hw->ctr_hit = 0;
#endif
        hdmiToCore1(soundOnCore1 && !extAudio());
        if (cardOn && !sdstream_active())
            sdstream_run(1); // after the menu
        fpsOverlayUpdate();
        if (mvsLoaded)
        {
            // the MVS: Select inserts a coin; the Test menu row's test button
            if (in & NG_IN_SELECT1)
                in = (in & ~NG_IN_SELECT1) | NG_IN_COIN1;
            if (in & NG_IN_SELECT2)
                in = (in & ~NG_IN_SELECT2) | NG_IN_COIN2;
            if (testHold > 0)
            {
                testHold--;
                in |= NG_IN_TEST;
            }
        }
        ng_run_frame(in);
#if NG_FPS_LOG && !NG_FRAME_STATS && NG_FB_CHECK
        fbCheckFrame();
#endif
#if NG_FPS_LOG && !NG_FRAME_STATS && NG_FORCE_RESYNC && HSTX && !FRENS_LCD
        // a measuring build: the display's output rebuilt every NG_FORCE_RESYNC
        // frames, as its driver does when it falls out of step (the pacing
        // must follow its frame's new start)
        if (frameCount % NG_FORCE_RESYNC == NG_FORCE_RESYNC / 2)
        {
            video_output_request_resync();
            cdNote("display: output rebuilt on purpose at frame %lu\n", (unsigned long)frameCount);
        }
#endif
#if NG_FRAME_STATS
        const uint32_t tRun = time_us_32();
#endif
        makeSound();
        pushFrameSound();
        if (cdOn)
            cdFrameEnd();
#if NG_AUTOPLAY && defined(NG_FORCE_DISC) && NG_FPS_LOG && !NG_FRAME_STATS
        if (tourNext())
            break; // (the frame's rest is the game before's)
#endif
        if (cpagerOn)
            cpagerService(); // the pages read handed over, the next ones (read ahead) given to the reader
        if (cdOn)
            bramTick();
        else
            memcardTick();
        backupTick();
        uniTick();
        if (uniPowerCycle)
        {
            // core1 neither making sound nor drawing while the machine's
            // memory is cleared (as for a game's start)
            uniPowerCycle = false;
            waitSound();
            holdCore1(true);
            ng_power_cycle();
            holdCore1(false);
        }
#if NG_FRAME_STATS
        lastEndRel = tRun - frameStartUs;
        lastSoundUs = time_us_32() - tRun;
        statsFrame(time_us_32() - t0 - rowWaitUs);
        statsDrain();
        lastEndUs = time_us_32();
#elif NG_FPS_LOG
        fpsLogFrame(time_us_32() - t0 - rowWaitUs, drawing);
#else
        (void)t0;
#endif
#if NG_DIAG_BLACK
        diagFrame();
        statsDrain();
#endif
        break;
    }
    case State::Chooser:
        chooserFrame(a, in);
        break;
    case State::Failed:
        if (a & io::GamePadState::Button::START)
            enterGames();
        break;
    case State::NoGames:
        break;
    }
}

int main()
{
    // The clock: the pair FlashParams hold, 384 MHz when they hold neither of
    // the two (see NG_OVERCLOCK_KHZ); initAll() reconciles the Overclock
    // setting with them.
    Frens::setOverclockLimits(NG_CLOCKFREQ_KHZ, NG_OVERCLOCK_KHZ, NG_VOLTAGE, NG_OVERCLOCK_VOLTAGE);
    uint32_t clockKHz = NG_CLOCKFREQ_KHZ;
    vreg_voltage voltage = NG_VOLTAGE;
    const Frens::FlashParams *flashParams = (const Frens::FlashParams *)FLASHPARAM_ADDRESS;
    if (Frens::validateFlashParams(*flashParams))
    {
        clockKHz = flashParams->cpuFreqKHz;
        voltage = flashParams->voltage;
    }
#if NG_FORCE_OVERCLOCK
    // a measuring build at 504 MHz whatever FlashParams hold (they are not
    // written, so the settings stay as they are)
    clockKHz = NG_OVERCLOCK_KHZ;
    voltage = NG_OVERCLOCK_VOLTAGE;
#endif
    Frens::setClocksAndStartStdio(clockKHz, voltage);

    printf("==========================================================================================\n");
    printf("picoNeoGeo %s\n", SWVERSION);
    printf("Build date: %s %s\n", __DATE__, __TIME__);
    printf("HW_CONFIG=%d  HSTX=%d  CPU freq: %lu kHz\n", HW_CONFIG, HSTX, (unsigned long)(clock_get_hz(clk_sys) / 1000));
    printf("==========================================================================================\n");

#if NG_FRAME_STATS
    statsStartCounter();
#endif
    FrensSettings::initSettings(FrensSettings::ARCADE);
    ng_init();

    // No ROM is ever selected through the browser; the games are found below.
    char dummyRom[FF_MAX_LFN];
    dummyRom[0] = 0;
    clearRestartMark();
    sdOk = Frens::initAll(dummyRom, clockKHz, 0, 0, AUDIOBUFFERSIZE, false, true);

    if (sdOk)
    {
        // loadsettings() inside initAll resets every setting when
        // settings.currentDir does not exist. There is no ROM browser to
        // create it, so make it (FR_EXIST later on is fine) and load again.
        f_mkdir("/roms");
        f_mkdir(ARCADEROOT);
        f_mkdir(ROMROOT);
        FrensSettings::loadsettings();
    }
    // All arcade games share /settings_ARC.dat and with it currentDir. Keep it
    // at /roms/arcade, which every arcade game creates.
    strcpy(settings.currentDir, ARCADEROOT);
    g_settings_visibility = g_settings_visibility_tm;
    g_available_screen_modes = g_available_screen_modes_ct;
    if (!g_available_screen_modes[static_cast<int>(settings.screenMode)])
        settings.screenMode = ScreenMode::NOSCANLINE_1_1;
    Frens::applyScreenMode(settings.screenMode);
    // The saved volume, on the DAC or the PWM output (initAll() sets it as well).
    Frens::setVolume(settings.volumeLevel);

#if WII_PIN_SDA >= 0 and WII_PIN_SCL >= 0
    // after initAll(), so after the DAC: see wiipadPoll()
    if (!wiipad_is_connected())
        wiipad_begin();
#endif

    video_output_set_background_task(soundTask);
    ng_synth_set_yield(synthYield);
    soundOnCore1 = true;
    printf("Sound on core1\n");

    ng_set_framebuffer(fbLine(PIC_Y), SCREENWIDTH);
    ng_set_row_hook(rowHook);
    ng_set_row_drawn_hook(rowDrawn);
    drawOnCore1Start();
    printf("Drawing on core1\n");
    // the video RAM the drawing never reads, in PSRAM (without PSRAM no game
    // starts, see drawNoGamesScreen())
    ng_set_vram_cold((uint16_t *)psramAlloc(NG_VRAM_COLD * sizeof(uint16_t)));
    {
        uint16_t *const pal = (uint16_t *)psramAlloc(NG_PALETTE_WORDS * sizeof(uint16_t));
        ng_set_palette_ram(pal);
        memcard = (uint8_t *)psramAlloc(NG_MEMCARD_BYTES);
#if NG_DIAG_BLACK
        diagPal = pal;
        outRing = (char *)psramAlloc(OUT_RING); // now: a game may take the rest of PSRAM
#endif
    }
    core1Log = (uint32_t(*)[SLOT_LOG_MAX])psramAlloc(sizeof(uint32_t) * SOUND_SLOTS * SLOT_LOG_MAX);
#if NG_PC_PROFILE
    pcpStart();
#endif

    printf("PSRAM: %s; SRAM heap free %lu KB\n", Frens::isPsramEnabled() ? "yes" : "no: the games cannot run",
           (unsigned long)(sramHeapFree() / 1024));
    if (sdOk && Frens::isPsramEnabled())
    {
        readConfig();
        biosOk = loadBios();
        scanGames();
        scanDiscs();
    }
    openFlashPart();
    // started again after copying a game's data into flash: that game at once
    const int restartGame = takeRestartStart();
#ifdef NG_FORCE_DISC
    // (the tour's place, after a restart for a copy into flash)
    if (restartGame >= 0 && (watchdog_hw->scratch[2] & 0xff000000u) == TOUR_MARK)
        tourAt = (int)(watchdog_hw->scratch[2] & 0xffu);
    watchdog_hw->scratch[2] = 0;
#endif
    if (restartGame >= 0 && biosOk)
        startGame(restartGame);
    else
        enterGames();

    lastFrameUs = Frens::time_us();
    while (true)
        processPerFrame();
}
