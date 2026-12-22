// license:GPL-2.0+
// copyright-holders:Jarek Burczynski,Tatsuyuki Satoh
/*
 * The YM2610's sound: MAME 0.229's fm.cpp (YM2610 path) and ymdeltat.cpp in
 * plain C. See ng_fm.h.
 *
 * Differences from fm.cpp, none of them audible:
 *   - tl_tab is kept as its 256 bases (tl_lookup), sin_tab is uint16 (every
 *     value fits);
 *   - fn_table (4096 uint32) is computed as needed from a 16.16 factor;
 *   - lfo_pm_table (128 KB) is computed as needed from lfo_pm_output, and
 *     kept per channel while the LFO step and the frequency stay;
 *   - the timers, the status register and the end-of-sample flags are gone
 *     (ng_ym.c), as are the SSG's I/O ports.
 */
#include "ng_fm.h"

#include <math.h>
#include <string.h>

#include "ng_port.h"
#include "ng_vcache.h"
#include "ym_ssg.h"

#define FREQ_SH 16 /* 16.16 fixed point (frequency calculations) */
#define EG_SH 16   /* 16.16 fixed point (envelope generator timing) */
#define LFO_SH 24  /* 8.24 fixed point (LFO calculations) */
#define FREQ_MASK ((1 << FREQ_SH) - 1)

#define ENV_BITS 10
#define ENV_LEN (1 << ENV_BITS)
#define ENV_STEP (128.0 / ENV_LEN)

#define MAX_ATT_INDEX (ENV_LEN - 1) /* 1023 */
#define MIN_ATT_INDEX (0)

#define EG_ATT 4
#define EG_DEC 3
#define EG_SUS 2
#define EG_REL 1
#define EG_OFF 0

#define SIN_BITS 10
#define SIN_LEN (1 << SIN_BITS)
#define SIN_MASK (SIN_LEN - 1)

#define TL_RES_LEN (256)
#define TL_TAB_LEN (13 * 2 * TL_RES_LEN)
#define ENV_QUIET (TL_TAB_LEN >> 3)

#define MAXOUT (+32767)
#define MINOUT (-32768)

#define OUTD_RIGHT 1
#define OUTD_LEFT 2
#define OUTD_CENTER 3

#define ADPCM_SHIFT 16         /* frequency step rate */
#define ADPCMA_ADDRESS_SHIFT 8 /* adpcm A address shift */

#define DELTAT_SHIFT 16
#define DELTAT_DELTA_MAX (24576)
#define DELTAT_DELTA_MIN (127)
#define DELTAT_DELTA_DEF (127)
#define DELTAT_DECODE_RANGE 32768
#define DELTAT_DECODE_MIN (-(DELTAT_DECODE_RANGE))
#define DELTAT_DECODE_MAX ((DELTAT_DECODE_RANGE)-1)

#define SLOT1 0
#define SLOT2 2
#define SLOT3 1
#define SLOT4 3

#define OPN_CHAN(N) (N & 3)
#define OPN_SLOT(N) ((N >> 2) & 3)

/* --- Tables ------------------------------------------------------------------ */

/* Read for every sample, so in SRAM on the board (ng_port.h). */
/* fm.cpp's tl_tab[p] is +/-(tl_base[(p >> 1) & 255] >> (p >> 9)), the sign
 * in bit 0: kept as its 256 bases (512 bytes, not 13 KB of SRAM) */
static int16_t NG_RAM_DATA tl_base[TL_RES_LEN];
static uint16_t NG_RAM_DATA sin_tab[SIN_LEN];
static int16_t NG_RAM_DATA jedi_table[49 * 16];
static int tables_ready;

/* sustain level table (3dB per step) */
#define SC(db) (uint32_t)(db * (4.0 / ENV_STEP))
static const uint32_t NG_RAM_CONST sl_table[16] = {SC(0), SC(1), SC(2),  SC(3),  SC(4),  SC(5),  SC(6),  SC(7),
                                                   SC(8), SC(9), SC(10), SC(11), SC(12), SC(13), SC(14), SC(31)};
#undef SC

#define RATE_STEPS (8)
static const uint8_t NG_RAM_CONST eg_inc[19 * RATE_STEPS] = {
    /*cycle:0 1  2 3  4 5  6 7*/
    /* 0 */ 0,  1,  0,  1,  0,  1,  0,  1,  /* rates 00..11 0 (increment by 0 or 1) */
    /* 1 */ 0,  1,  0,  1,  1,  1,  0,  1,  /* rates 00..11 1 */
    /* 2 */ 0,  1,  1,  1,  0,  1,  1,  1,  /* rates 00..11 2 */
    /* 3 */ 0,  1,  1,  1,  1,  1,  1,  1,  /* rates 00..11 3 */
    /* 4 */ 1,  1,  1,  1,  1,  1,  1,  1,  /* rate 12 0 (increment by 1) */
    /* 5 */ 1,  1,  1,  2,  1,  1,  1,  2,  /* rate 12 1 */
    /* 6 */ 1,  2,  1,  2,  1,  2,  1,  2,  /* rate 12 2 */
    /* 7 */ 1,  2,  2,  2,  1,  2,  2,  2,  /* rate 12 3 */
    /* 8 */ 2,  2,  2,  2,  2,  2,  2,  2,  /* rate 13 0 (increment by 2) */
    /* 9 */ 2,  2,  2,  4,  2,  2,  2,  4,  /* rate 13 1 */
    /*10 */ 2,  4,  2,  4,  2,  4,  2,  4,  /* rate 13 2 */
    /*11 */ 2,  4,  4,  4,  2,  4,  4,  4,  /* rate 13 3 */
    /*12 */ 4,  4,  4,  4,  4,  4,  4,  4,  /* rate 14 0 (increment by 4) */
    /*13 */ 4,  4,  4,  8,  4,  4,  4,  8,  /* rate 14 1 */
    /*14 */ 4,  8,  4,  8,  4,  8,  4,  8,  /* rate 14 2 */
    /*15 */ 4,  8,  8,  8,  4,  8,  8,  8,  /* rate 14 3 */
    /*16 */ 8,  8,  8,  8,  8,  8,  8,  8,  /* rates 15 0, 15 1, 15 2, 15 3 (increment by 8) */
    /*17 */ 16, 16, 16, 16, 16, 16, 16, 16, /* rates 15 2, 15 3 for attack */
    /*18 */ 0,  0,  0,  0,  0,  0,  0,  0,  /* infinity rates for attack and decay(s) */
};

#define O(a) (a * RATE_STEPS)
static const uint8_t NG_RAM_CONST eg_rate_select[32 + 64 + 32] = {
    /* 32 infinite time rates */
    O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18),
    O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18), O(18),
    /* rates 00-11 */
    O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1),
    O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3),
    O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3), O(0), O(1), O(2), O(3),
    /* rate 12 */
    O(4), O(5), O(6), O(7),
    /* rate 13 */
    O(8), O(9), O(10), O(11),
    /* rate 14 */
    O(12), O(13), O(14), O(15),
    /* rate 15 */
    O(16), O(16), O(16), O(16),
    /* 32 dummy rates (same as 15 3) */
    O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16),
    O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16), O(16)};
#undef O

static const uint8_t NG_RAM_CONST eg_rate_shift[32 + 64 + 32] = {
    /* 32 infinite time rates */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* rates 00-11 */
    11, 11, 11, 11, 10, 10, 10, 10, 9, 9, 9, 9, 8, 8, 8, 8, 7, 7, 7, 7, 6, 6, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4, 3, 3, 3,
    3, 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0,
    /* rate 12 */
    0, 0, 0, 0,
    /* rate 13 */
    0, 0, 0, 0,
    /* rate 14 */
    0, 0, 0, 0,
    /* rate 15 */
    0, 0, 0, 0,
    /* 32 dummy rates (same as 15 3) */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

static const uint8_t dt_tab_base[4 * 32] = {
    /* this is YM2151 and YM2612 phase increment data (in 10.10 fixed point format)*/
    /* FD=0 */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    /* FD=1 */
    0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 8, 8,
    /* FD=2 */
    1, 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 16, 16, 16,
    /* FD=3 */
    2, 2, 2, 2, 2, 3, 3, 3, 4, 4, 4, 5, 5, 6, 6, 7, 8, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 20, 22, 22, 22, 22};

/* OPN key frequency number -> key code follow table */
static const uint8_t NG_RAM_CONST opn_fktable[16] = {0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 3, 3, 3, 3, 3, 3};

/* 8 LFO speed parameters: samples (at the chip's rate) per LFO level */
static const uint32_t lfo_samples_per_step[8] = {108, 77, 71, 67, 62, 44, 8, 5};

/* AM depths 0, 1.4, 5.9, 11.8 dB: shifts of the 0..126 triangle */
static const uint8_t lfo_ams_depth_shift[4] = {8, 3, 1, 0};

/* PM: the first quarter of the waveform per F-NUMBER bit (4-10) and depth */
static const uint8_t NG_RAM_CONST lfo_pm_output[7 * 8][8] = {
    /* FNUM BIT 4: 000 0001xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 1, 1, 1},
    /* FNUM BIT 5: 000 0010xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 1, 1, 2, 2, 2, 3},
    /* FNUM BIT 6: 000 0100xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 1}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 1, 1, 2, 2, 2, 3}, {0, 0, 2, 3, 4, 4, 5, 6},
    /* FNUM BIT 7: 000 1000xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0, 1, 1}, {0, 0, 0, 0, 1, 1, 1, 1},
    {0, 0, 0, 1, 1, 1, 1, 2}, {0, 0, 1, 1, 2, 2, 2, 3}, {0, 0, 2, 3, 4, 4, 5, 6}, {0, 0, 4, 6, 8, 8, 0xa, 0xc},
    /* FNUM BIT 8: 001 0000xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 1, 1, 1, 1}, {0, 0, 0, 1, 1, 1, 2, 2}, {0, 0, 1, 1, 2, 2, 3, 3},
    {0, 0, 1, 2, 2, 2, 3, 4}, {0, 0, 2, 3, 4, 4, 5, 6}, {0, 0, 4, 6, 8, 8, 0xa, 0xc}, {0, 0, 8, 0xc, 0x10, 0x10, 0x14, 0x18},
    /* FNUM BIT 9: 010 0000xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 2, 2, 2, 2}, {0, 0, 0, 2, 2, 2, 4, 4}, {0, 0, 2, 2, 4, 4, 6, 6},
    {0, 0, 2, 4, 4, 4, 6, 8}, {0, 0, 4, 6, 8, 8, 0xa, 0xc}, {0, 0, 8, 0xc, 0x10, 0x10, 0x14, 0x18},
    {0, 0, 0x10, 0x18, 0x20, 0x20, 0x28, 0x30},
    /* FNUM BIT10: 100 0000xxxx */
    {0, 0, 0, 0, 0, 0, 0, 0}, {0, 0, 0, 0, 4, 4, 4, 4}, {0, 0, 0, 4, 4, 4, 8, 8}, {0, 0, 4, 4, 8, 8, 0xc, 0xc},
    {0, 0, 4, 8, 8, 8, 0xc, 0x10}, {0, 0, 8, 0xc, 0x10, 0x10, 0x14, 0x18}, {0, 0, 0x10, 0x18, 0x20, 0x20, 0x28, 0x30},
    {0, 0, 0x20, 0x30, 0x40, 0x40, 0x50, 0x60},
};

/* ADPCM-A: 16 * 1.1^N */
static const int16_t adpcm_steps[49] = {16,  17,  19,  21,  23,  25,  28,  31,  34,  37,  41,   45,   50,
                                        55,  60,  66,  73,  80,  88,  97,  107, 118, 130, 143,  157,  173,
                                        190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494,  544,  598,
                                        658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552};
static const int16_t NG_RAM_CONST adpcma_step_inc[8] = {-1 * 16, -1 * 16, -1 * 16, -1 * 16, 2 * 16, 5 * 16, 7 * 16, 9 * 16};

/* ADPCM-B */
static const int8_t NG_RAM_CONST deltat_tableB1[16] = {1, 3, 5, 7, 9, 11, 13, 15, -1, -3, -5, -7, -9, -11, -13, -15};
static const uint8_t NG_RAM_CONST deltat_tableB2[16] = {57, 57, 57, 57, 77, 102, 128, 153,
                                                        57, 57, 57, 57, 77, 102, 128, 153};

/* --- State ------------------------------------------------------------------- */

typedef struct
{
    const int32_t *DT; /* detune: the chip's dt_tab row */
    uint8_t KSR;       /* key scale rate: 3 - KS */
    uint32_t ar, d1r, d2r, rr;
    uint8_t ksr; /* key scale rate: kcode >> KSR */
    uint32_t mul;

    uint32_t phase;
    int32_t Incr;

    uint8_t state;
    uint32_t tl;
    int32_t volume;
    uint32_t sl;
    uint32_t vol_out;

    uint8_t eg_sh_ar, eg_sel_ar, eg_sh_d1r, eg_sel_d1r, eg_sh_d2r, eg_sel_d2r, eg_sh_rr, eg_sel_rr;
    uint8_t ssg, ssgn;
    uint32_t key;
    uint32_t AMmask;
} slot_t;

typedef struct
{
    slot_t SLOT[4];
    uint8_t ALGO, FB;
    int32_t op1_out[2];
    int32_t *connect1, *connect3, *connect2, *connect4;
    int32_t *mem_connect;
    int32_t mem_value;
    int32_t pms;  /* PM depth * 32 */
    uint8_t ams;  /* AM depth shift */
    uint32_t fc;
    uint8_t kcode;
    uint32_t block_fnum;
    uint32_t pm_key;    /* what pm_offset was computed for */
    int32_t pm_offset;  /* lfo_pm_table's value for pm_key */
} ch_t;

typedef struct
{
    uint8_t flag; /* playing */
    uint8_t now_data;
    uint32_t now_addr; /* nibbles */
    uint32_t now_step;
    uint32_t step;
    uint32_t start, end;
    uint8_t IL;
    int32_t adpcm_acc;
    int32_t adpcm_step;
    int32_t adpcm_out;
    int8_t vol_mul;
    uint8_t vol_shift;
    int32_t *pan;
    uint32_t blk;      /* the samples' block it reads (paged), ~0: none */
    const uint8_t *bp; /* its bytes */
} adpcma_t;

typedef struct
{
    int32_t *pan;
    uint32_t now_addr, now_step, step;
    uint32_t start, end;
    uint32_t delta;
    int32_t volume;
    int32_t acc, adpcmd, adpcml, prev_acc;
    uint8_t now_data;
    uint8_t portstate;
    uint8_t reg[16];
    uint32_t blk;      /* as adpcma_t's */
    const uint8_t *bp;
} deltat_t;

static struct
{
    uint32_t clock, rate;
    double freqbase;
    uint32_t fn_k; /* fn_table[i] = (i * fn_k) >> 16 */
    uint32_t fn_max;
    int32_t dt_tab[8][32];

    uint8_t mode, fn_h;
    struct
    {
        uint32_t fc[3];
        uint8_t fn_h;
        uint8_t kcode[3];
        uint32_t block_fnum[3];
    } SL3;

    uint32_t eg_cnt, eg_timer, eg_timer_add, eg_timer_overflow;
    uint32_t lfo_cnt, lfo_inc, lfo_freq[8];
    uint32_t LFO_AM;
    int32_t LFO_PM;

    int32_t m2, c1, c2, mem;
    int32_t out_fm[6];
    uint32_t pan[12];
    ch_t CH[6];

    adpcma_t a[6];
    uint8_t adpcmTL;
    uint8_t areg[0x30];
    int32_t out_adpcm[4];

    deltat_t b;
    int32_t out_delta[4];

    const uint8_t *va, *vb;
    uint32_t va_size, vb_size;
    uint8_t paged;     /* the samples through ng_vcache (va and vb NULL) */
    uint8_t vb_region; /* B's own samples (paged) */

    ym_ssg_t ssg;
} fm; /* SRAM (.bss) */

/* The samples' byte at a of A (region 0) or B (1) for user u (ng_vcache.h),
 * the block in hand at *blk / *bp; a block not here plays as silence
 * (0x80: the two nibbles cancel). */
static uint8_t paged_byte(int u, int region, uint32_t a, uint32_t end, uint32_t *blk, const uint8_t **bp)
{
    const uint32_t b = a >> NG_VBLK_SHIFT;
    if (b != *blk)
    {
        const uint8_t *p = ng_vcache_enter(u, region, b, end >> NG_VBLK_SHIFT);
        if (!p)
            return 0x80;
        *blk = b;
        *bp = p;
    }
    return (*bp)[a & (NG_VBLK - 1)];
}

/* the SSG's samples of a render call, before the mix */
#define SSG_CHUNK 256
static int16_t NG_RAM_DATA ssg_buf[SSG_CHUNK] __attribute__((aligned(4)));

static void tables_init(void)
{
    if (tables_ready)
        return;
    for (int x = 0; x < TL_RES_LEN; x++)
    {
        double m = (1 << 16) / pow(2, (x + 1) * (ENV_STEP / 4.0) / 8.0);
        m = floor(m);
        int n = (int)m; /* 16 bits here */
        n >>= 4;        /* 12 bits here */
        if (n & 1)      /* round to nearest */
            n = (n >> 1) + 1;
        else
            n = n >> 1;
        n <<= 2; /* 13 bits here (as in real chip) */
        tl_base[x] = (int16_t)n;
    }
    for (int i = 0; i < SIN_LEN; i++)
    {
        /* non-standard sinus */
        double m = sin(((i * 2) + 1) * M_PI / SIN_LEN); /* checked against the real chip */
        double o;
        if (m > 0.0)
            o = 8 * log(1.0 / m) / log(2.0); /* convert to 'decibels' */
        else
            o = 8 * log(-1.0 / m) / log(2.0);
        o = o / (ENV_STEP / 4);
        int n = (int)(2.0 * o);
        if (n & 1) /* round to nearest */
            n = (n >> 1) + 1;
        else
            n = n >> 1;
        sin_tab[i] = (uint16_t)(n * 2 + (m >= 0.0 ? 0 : 1));
    }
    for (int step = 0; step < 49; step++)
        for (int nib = 0; nib < 16; nib++)
        {
            const int value = (2 * (nib & 0x07) + 1) * adpcm_steps[step] / 8;
            jedi_table[step * 16 + nib] = (int16_t)((nib & 0x08) ? -value : value);
        }
    tables_ready = 1;
}

/* --- FM ---------------------------------------------------------------------- */

static inline void FM_KEYON(ch_t *CH, int s)
{
    slot_t *SLOT = &CH->SLOT[s];
    if (!SLOT->key)
    {
        SLOT->key = 1;
        SLOT->phase = 0; /* restart Phase Generator */
        SLOT->ssgn = (SLOT->ssg & 0x04) >> 1;
        SLOT->state = EG_ATT;
    }
}

static inline void FM_KEYOFF(ch_t *CH, int s)
{
    slot_t *SLOT = &CH->SLOT[s];
    if (SLOT->key)
    {
        SLOT->key = 0;
        if (SLOT->state > EG_REL)
            SLOT->state = EG_REL; /* phase -> Release */
    }
}

static void setup_connection(ch_t *CH, int ch)
{
    int32_t *carrier = &fm.out_fm[ch];
    int32_t **om1 = &CH->connect1;
    int32_t **om2 = &CH->connect3;
    int32_t **oc1 = &CH->connect2;
    int32_t **memc = &CH->mem_connect;

    switch (CH->ALGO)
    {
    case 0:
        /* M1---C1---MEM---M2---C2---OUT */
        *om1 = &fm.c1;
        *oc1 = &fm.mem;
        *om2 = &fm.c2;
        *memc = &fm.m2;
        break;
    case 1:
        /* M1------+-MEM---M2---C2---OUT */
        /*      C1-+                     */
        *om1 = &fm.mem;
        *oc1 = &fm.mem;
        *om2 = &fm.c2;
        *memc = &fm.m2;
        break;
    case 2:
        /* M1-----------------+-C2---OUT */
        /*      C1---MEM---M2-+          */
        *om1 = &fm.c2;
        *oc1 = &fm.mem;
        *om2 = &fm.c2;
        *memc = &fm.m2;
        break;
    case 3:
        /* M1---C1---MEM------+-C2---OUT */
        /*                 M2-+          */
        *om1 = &fm.c1;
        *oc1 = &fm.mem;
        *om2 = &fm.c2;
        *memc = &fm.c2;
        break;
    case 4:
        /* M1---C1-+-OUT */
        /* M2---C2-+     */
        *om1 = &fm.c1;
        *oc1 = carrier;
        *om2 = &fm.c2;
        *memc = &fm.mem; /* store it anywhere where it will not be used */
        break;
    case 5:
        /*    +----C1----+     */
        /* M1-+-MEM---M2-+-OUT */
        /*    +----C2----+     */
        *om1 = NULL; /* special mark */
        *oc1 = carrier;
        *om2 = carrier;
        *memc = &fm.m2;
        break;
    case 6:
        /* M1---C1-+     */
        /*      M2-+-OUT */
        /*      C2-+     */
        *om1 = &fm.c1;
        *oc1 = carrier;
        *om2 = carrier;
        *memc = &fm.mem;
        break;
    case 7:
        /* M1-+     */
        /* C1-+-OUT */
        /* M2-+     */
        /* C2-+     */
        *om1 = carrier;
        *oc1 = carrier;
        *om2 = carrier;
        *memc = &fm.mem;
        break;
    }
    CH->connect4 = carrier;
}

static inline void set_det_mul(ch_t *CH, slot_t *SLOT, int v)
{
    SLOT->mul = (v & 0x0f) ? (v & 0x0f) * 2 : 1;
    SLOT->DT = fm.dt_tab[(v >> 4) & 7];
    CH->SLOT[SLOT1].Incr = -1;
}

static inline void set_tl(slot_t *SLOT, int v)
{
    SLOT->tl = (v & 0x7f) << (ENV_BITS - 7); /* 7bit TL */
}

static inline void set_ar_ksr(ch_t *CH, slot_t *SLOT, int v)
{
    uint8_t old_KSR = SLOT->KSR;
    SLOT->ar = (v & 0x1f) ? 32 + ((v & 0x1f) << 1) : 0;
    SLOT->KSR = 3 - (v >> 6);
    if (SLOT->KSR != old_KSR)
        CH->SLOT[SLOT1].Incr = -1;

    /* refresh Attack rate */
    if ((SLOT->ar + SLOT->ksr) < 32 + 62)
    {
        SLOT->eg_sh_ar = eg_rate_shift[SLOT->ar + SLOT->ksr];
        SLOT->eg_sel_ar = eg_rate_select[SLOT->ar + SLOT->ksr];
    }
    else
    {
        SLOT->eg_sh_ar = 0;
        SLOT->eg_sel_ar = 17 * RATE_STEPS;
    }
}

static inline void set_dr(slot_t *SLOT, int v)
{
    SLOT->d1r = (v & 0x1f) ? 32 + ((v & 0x1f) << 1) : 0;
    SLOT->eg_sh_d1r = eg_rate_shift[SLOT->d1r + SLOT->ksr];
    SLOT->eg_sel_d1r = eg_rate_select[SLOT->d1r + SLOT->ksr];
}

static inline void set_sr(slot_t *SLOT, int v)
{
    SLOT->d2r = (v & 0x1f) ? 32 + ((v & 0x1f) << 1) : 0;
    SLOT->eg_sh_d2r = eg_rate_shift[SLOT->d2r + SLOT->ksr];
    SLOT->eg_sel_d2r = eg_rate_select[SLOT->d2r + SLOT->ksr];
}

static inline void set_sl_rr(slot_t *SLOT, int v)
{
    SLOT->sl = sl_table[v >> 4];
    SLOT->rr = 34 + ((v & 0x0f) << 2);
    SLOT->eg_sh_rr = eg_rate_shift[SLOT->rr + SLOT->ksr];
    SLOT->eg_sel_rr = eg_rate_select[SLOT->rr + SLOT->ksr];
}

/* fm.cpp's tl_tab[p] */
static inline int32_t tl_lookup(uint32_t p)
{
    if (p >= TL_TAB_LEN)
        return 0;
    const int32_t v = tl_base[(p >> 1) & (TL_RES_LEN - 1)] >> (p >> 9);
    return (p & 1) ? -v : v;
}

static inline int32_t op_calc(uint32_t phase, unsigned int env, int32_t pm)
{
    return tl_lookup((env << 3) + sin_tab[(((int32_t)((phase & ~FREQ_MASK) + ((uint32_t)pm << 15))) >> FREQ_SH) & SIN_MASK]);
}

static inline int32_t op_calc1(uint32_t phase, unsigned int env, int32_t pm)
{
    return tl_lookup((env << 3) + sin_tab[(((int32_t)((phase & ~FREQ_MASK) + (uint32_t)pm)) >> FREQ_SH) & SIN_MASK]);
}

/* fm.cpp's fn_table[i]: (uint32_t)(i * 32 * freqbase * (1 << (FREQ_SH - 10))) */
static inline uint32_t fn_table(uint32_t i)
{
    return (uint32_t)(((uint64_t)i * fm.fn_k) >> 16);
}

/* lfo_pm_table[fnum * 256 + pms + lfo_pm] of fm.cpp */
static int32_t lfo_pm_value(uint32_t block_fnum, int32_t pms, int32_t lfo_pm)
{
    const unsigned fnum7 = (block_fnum & 0x7f0) >> 4;
    const unsigned depth = (unsigned)pms >> 5;
    const unsigned q = (unsigned)lfo_pm >> 3, s = (unsigned)lfo_pm & 7;
    const unsigned step = (q & 1) ? (s ^ 7) : s;
    int32_t v = 0;
    for (unsigned b = 0; b < 7; b++)
        if (fnum7 & (1u << b))
            v += lfo_pm_output[b * 8 + depth][step];
    return (q & 2) ? -v : v;
}

static inline void NG_HOT(advance_lfo)(void)
{
    if (fm.lfo_inc) /* LFO enabled ? */
    {
        fm.lfo_cnt += fm.lfo_inc;
        const uint8_t pos = (fm.lfo_cnt >> LFO_SH) & 127;
        /* triangle: AM 0 to 126 step +2, 126 to 0 step -2 */
        fm.LFO_AM = pos < 64 ? (uint32_t)(pos & 63) * 2 : 126 - (uint32_t)(pos & 63) * 2;
        /* PM works with 4 times slower clock */
        fm.LFO_PM = pos >> 2;
    }
    else
    {
        fm.LFO_AM = 0;
        fm.LFO_PM = 0;
    }
}

static void NG_HOT(advance_eg_channel)(slot_t *SLOT)
{
    for (int i = 0; i < 4; i++, SLOT++)
    {
        unsigned int swap_flag = 0; /* SSG-EG swap flag */

        switch (SLOT->state)
        {
        case EG_ATT: /* attack phase */
            if (!(fm.eg_cnt & ((1 << SLOT->eg_sh_ar) - 1)))
            {
                SLOT->volume += (~SLOT->volume * (eg_inc[SLOT->eg_sel_ar + ((fm.eg_cnt >> SLOT->eg_sh_ar) & 7)])) >> 4;
                if (SLOT->volume <= MIN_ATT_INDEX)
                {
                    SLOT->volume = MIN_ATT_INDEX;
                    SLOT->state = EG_DEC;
                }
            }
            break;

        case EG_DEC: /* decay phase */
            if (!(fm.eg_cnt & ((1 << SLOT->eg_sh_d1r) - 1)))
            {
                const int inc = eg_inc[SLOT->eg_sel_d1r + ((fm.eg_cnt >> SLOT->eg_sh_d1r) & 7)];
                SLOT->volume += (SLOT->ssg & 0x08) ? 4 * inc : inc; /* SSG EG type envelope */
                if (SLOT->volume >= (int32_t)(SLOT->sl))
                    SLOT->state = EG_SUS;
            }
            break;

        case EG_SUS: /* sustain phase */
            if (SLOT->ssg & 0x08) /* SSG EG type envelope selected */
            {
                if (!(fm.eg_cnt & ((1 << SLOT->eg_sh_d2r) - 1)))
                {
                    SLOT->volume += 4 * eg_inc[SLOT->eg_sel_d2r + ((fm.eg_cnt >> SLOT->eg_sh_d2r) & 7)];
                    if (SLOT->volume >= ENV_QUIET)
                    {
                        SLOT->volume = MAX_ATT_INDEX;
                        if (SLOT->ssg & 0x01) /* bit 0 = hold */
                        {
                            if (!(SLOT->ssgn & 1)) /* have we swapped once ??? */
                                swap_flag = (SLOT->ssg & 0x02) | 1; /* bit 1 = alternate */
                        }
                        else
                        {
                            /* same as KEY-ON operation: restart the phase generator */
                            SLOT->phase = 0;
                            SLOT->volume = 511;
                            SLOT->state = EG_ATT;
                            swap_flag = (SLOT->ssg & 0x02); /* bit 1 = alternate */
                        }
                    }
                }
            }
            else
            {
                if (!(fm.eg_cnt & ((1 << SLOT->eg_sh_d2r) - 1)))
                {
                    SLOT->volume += eg_inc[SLOT->eg_sel_d2r + ((fm.eg_cnt >> SLOT->eg_sh_d2r) & 7)];
                    if (SLOT->volume >= MAX_ATT_INDEX)
                        SLOT->volume = MAX_ATT_INDEX; /* do not change SLOT->state (verified on real chip) */
                }
            }
            break;

        case EG_REL: /* release phase */
            if (!(fm.eg_cnt & ((1 << SLOT->eg_sh_rr) - 1)))
            {
                /* SSG-EG affects Release phase also (Nemesis) */
                SLOT->volume += eg_inc[SLOT->eg_sel_rr + ((fm.eg_cnt >> SLOT->eg_sh_rr) & 7)];
                if (SLOT->volume >= MAX_ATT_INDEX)
                {
                    SLOT->volume = MAX_ATT_INDEX;
                    SLOT->state = EG_OFF;
                }
            }
            break;
        }

        unsigned int out = (uint32_t)SLOT->volume;
        /* negate output (changes come from alternate bit, init comes from attack bit) */
        if ((SLOT->ssg & 0x08) && (SLOT->ssgn & 2) && (SLOT->state > EG_REL))
            out ^= MAX_ATT_INDEX;
        /* stored before ssgn changes below */
        SLOT->vol_out = out + SLOT->tl;
        SLOT->ssgn ^= swap_flag;
    }
}

/* the phase step of a slot under the LFO's PM (fm.cpp's update_phase_lfo_*) */
static inline uint32_t pm_incr(const slot_t *SLOT, uint32_t block_fnum, int32_t offset)
{
    block_fnum = block_fnum * 2 + (uint32_t)offset;
    const uint8_t blk = (block_fnum & 0x7000) >> 12;
    const uint32_t fn = block_fnum & 0xfff;
    const int kc = (blk << 2) | opn_fktable[fn >> 8];
    int fc = (int)(fn_table(fn) >> (7 - blk)) + SLOT->DT[kc];
    /* detects frequency overflow (credits to Nemesis) */
    if (fc < 0)
        fc += (int)fm.fn_max;
    return (uint32_t)(fc * (int)SLOT->mul) >> 1;
}

static inline void update_phase_lfo_slot(slot_t *SLOT, int32_t pms, uint32_t block_fnum)
{
    const int32_t offset = lfo_pm_value(block_fnum, pms, fm.LFO_PM);
    if (offset)
        SLOT->phase += pm_incr(SLOT, block_fnum, offset);
    else
        SLOT->phase += SLOT->Incr;
}

static inline void update_phase_lfo_channel(ch_t *CH)
{
    const uint32_t key = (CH->block_fnum & 0x7f0) | ((uint32_t)CH->pms << 11) | ((uint32_t)fm.LFO_PM << 20);
    if (key != CH->pm_key)
    {
        CH->pm_key = key;
        CH->pm_offset = lfo_pm_value(CH->block_fnum, CH->pms, fm.LFO_PM);
    }
    if (CH->pm_offset)
    {
        uint32_t block_fnum = CH->block_fnum * 2 + (uint32_t)CH->pm_offset;
        const uint8_t blk = (block_fnum & 0x7000) >> 12;
        const uint32_t fn = block_fnum & 0xfff;
        const int kc = (blk << 2) | opn_fktable[fn >> 8];
        const int fc = (int)(fn_table(fn) >> (7 - blk));
        for (int s = 0; s < 4; s++)
        {
            slot_t *SLOT = &CH->SLOT[s];
            int finc = fc + SLOT->DT[kc];
            if (finc < 0)
                finc += (int)fm.fn_max;
            SLOT->phase += (uint32_t)(finc * (int)SLOT->mul) >> 1;
        }
    }
    else
    {
        CH->SLOT[SLOT1].phase += CH->SLOT[SLOT1].Incr;
        CH->SLOT[SLOT2].phase += CH->SLOT[SLOT2].Incr;
        CH->SLOT[SLOT3].phase += CH->SLOT[SLOT3].Incr;
        CH->SLOT[SLOT4].phase += CH->SLOT[SLOT4].Incr;
    }
}

#define volume_calc(OP) ((OP)->vol_out + (AM & (OP)->AMmask))

static inline void NG_HOT(chan_calc)(ch_t *CH, int chnum)
{
    unsigned int eg_out;
    const uint32_t AM = fm.LFO_AM >> CH->ams;

    fm.m2 = fm.c1 = fm.c2 = fm.mem = 0;
    *CH->mem_connect = CH->mem_value; /* restore delayed sample (MEM) value to m2 or c2 */

    eg_out = volume_calc(&CH->SLOT[SLOT1]);
    {
        int32_t out = CH->op1_out[0] + CH->op1_out[1];
        CH->op1_out[0] = CH->op1_out[1];

        if (!CH->connect1)
            fm.mem = fm.c1 = fm.c2 = CH->op1_out[0]; /* algorithm 5 */
        else
            *CH->connect1 += CH->op1_out[0]; /* other algorithms */

        CH->op1_out[1] = 0;
        if (eg_out < ENV_QUIET) /* SLOT 1 */
        {
            if (!CH->FB)
                out = 0;
            CH->op1_out[1] = op_calc1(CH->SLOT[SLOT1].phase, eg_out, (int32_t)((uint32_t)out << CH->FB));
        }
    }

    eg_out = volume_calc(&CH->SLOT[SLOT3]);
    if (eg_out < ENV_QUIET) /* SLOT 3 */
        *CH->connect3 += op_calc(CH->SLOT[SLOT3].phase, eg_out, fm.m2);

    eg_out = volume_calc(&CH->SLOT[SLOT2]);
    if (eg_out < ENV_QUIET) /* SLOT 2 */
        *CH->connect2 += op_calc(CH->SLOT[SLOT2].phase, eg_out, fm.c1);

    eg_out = volume_calc(&CH->SLOT[SLOT4]);
    if (eg_out < ENV_QUIET) /* SLOT 4 */
        *CH->connect4 += op_calc(CH->SLOT[SLOT4].phase, eg_out, fm.c2);

    /* store current MEM */
    CH->mem_value = fm.mem;

    /* update phase counters AFTER output calculations */
    if (CH->pms)
    {
        if ((fm.mode & 0xc0) && chnum == 2)
        {
            /* the channel 3 special mode */
            update_phase_lfo_slot(&CH->SLOT[SLOT1], CH->pms, fm.SL3.block_fnum[1]);
            update_phase_lfo_slot(&CH->SLOT[SLOT2], CH->pms, fm.SL3.block_fnum[2]);
            update_phase_lfo_slot(&CH->SLOT[SLOT3], CH->pms, fm.SL3.block_fnum[0]);
            update_phase_lfo_slot(&CH->SLOT[SLOT4], CH->pms, CH->block_fnum);
        }
        else
            update_phase_lfo_channel(CH);
    }
    else /* no LFO phase modulation */
    {
        CH->SLOT[SLOT1].phase += CH->SLOT[SLOT1].Incr;
        CH->SLOT[SLOT2].phase += CH->SLOT[SLOT2].Incr;
        CH->SLOT[SLOT3].phase += CH->SLOT[SLOT3].Incr;
        CH->SLOT[SLOT4].phase += CH->SLOT[SLOT4].Incr;
    }
}

/* update phase increment and envelope generator */
static inline void refresh_fc_eg_slot(slot_t *SLOT, int fc, int kc)
{
    int ksr = kc >> SLOT->KSR;

    fc += SLOT->DT[kc];
    /* detects frequency overflow (credits to Nemesis) */
    if (fc < 0)
        fc += (int)fm.fn_max;
    /* (frequency) phase increment counter */
    SLOT->Incr = (fc * (int)SLOT->mul) >> 1;

    if (SLOT->ksr != ksr)
    {
        SLOT->ksr = (uint8_t)ksr;
        /* calculate envelope generator rates */
        if ((SLOT->ar + SLOT->ksr) < 32 + 62)
        {
            SLOT->eg_sh_ar = eg_rate_shift[SLOT->ar + SLOT->ksr];
            SLOT->eg_sel_ar = eg_rate_select[SLOT->ar + SLOT->ksr];
        }
        else
        {
            SLOT->eg_sh_ar = 0;
            SLOT->eg_sel_ar = 17 * RATE_STEPS;
        }
        SLOT->eg_sh_d1r = eg_rate_shift[SLOT->d1r + SLOT->ksr];
        SLOT->eg_sh_d2r = eg_rate_shift[SLOT->d2r + SLOT->ksr];
        SLOT->eg_sh_rr = eg_rate_shift[SLOT->rr + SLOT->ksr];
        SLOT->eg_sel_d1r = eg_rate_select[SLOT->d1r + SLOT->ksr];
        SLOT->eg_sel_d2r = eg_rate_select[SLOT->d2r + SLOT->ksr];
        SLOT->eg_sel_rr = eg_rate_select[SLOT->rr + SLOT->ksr];
    }
}

static void refresh_fc_eg_chan(ch_t *CH)
{
    if (CH->SLOT[SLOT1].Incr == -1)
    {
        const int fc = (int)CH->fc;
        const int kc = CH->kcode;
        refresh_fc_eg_slot(&CH->SLOT[SLOT1], fc, kc);
        refresh_fc_eg_slot(&CH->SLOT[SLOT2], fc, kc);
        refresh_fc_eg_slot(&CH->SLOT[SLOT3], fc, kc);
        refresh_fc_eg_slot(&CH->SLOT[SLOT4], fc, kc);
    }
}

/* the YM2610's prescaler: FM 1/144, SSG 1/8 (fm.cpp's OPNSetPres(144, 144, 8)) */
static void set_pres(void)
{
    fm.freqbase = ((double)fm.clock / fm.rate) / 144.0;
    fm.eg_timer_add = (uint32_t)((1 << EG_SH) * fm.freqbase);
    fm.eg_timer_overflow = 3 * (1 << EG_SH);

    ym_ssg_set_clock(&fm.ssg, fm.clock * 2 / 8, fm.rate);

    for (int d = 0; d <= 3; d++)
        for (int i = 0; i <= 31; i++)
        {
            const double rate =
                ((double)dt_tab_base[d * 32 + i]) * SIN_LEN * fm.freqbase * (1 << FREQ_SH) / ((double)(1 << 20));
            fm.dt_tab[d][i] = (int32_t)rate;
            fm.dt_tab[d + 4][i] = -fm.dt_tab[d][i];
        }
    fm.fn_k = (uint32_t)(32.0 * fm.freqbase * (1 << (FREQ_SH - 10)) * 65536.0);
    /* maximal frequency is required for Phase overflow calculation, register size is 17 bits (Nemesis) */
    fm.fn_max = (uint32_t)((double)0x20000 * fm.freqbase * (1 << (FREQ_SH - 10)));
    for (int i = 0; i < 8; i++)
        fm.lfo_freq[i] = (uint32_t)((1.0 / lfo_samples_per_step[i]) * (1 << LFO_SH) * fm.freqbase);
}

/* write a OPN mode register 0x20-0x2f */
static void write_mode(int r, int v)
{
    switch (r)
    {
    case 0x22: /* LFO FREQ */
        fm.lfo_inc = (v & 0x08) ? fm.lfo_freq[v & 7] : 0;
        break;
    case 0x27: /* mode, timer control: the channel 3 mode and CSM matter here */
        fm.mode = (uint8_t)v;
        break;
    case 0x28: /* key on / off */
    {
        uint8_t c = v & 0x03;
        if (c == 3)
            break;
        if (v & 0x04)
            c += 3;
        ch_t *CH = &fm.CH[c];
        if (v & 0x10)
            FM_KEYON(CH, SLOT1);
        else
            FM_KEYOFF(CH, SLOT1);
        if (v & 0x20)
            FM_KEYON(CH, SLOT2);
        else
            FM_KEYOFF(CH, SLOT2);
        if (v & 0x40)
            FM_KEYON(CH, SLOT3);
        else
            FM_KEYOFF(CH, SLOT3);
        if (v & 0x80)
            FM_KEYON(CH, SLOT4);
        else
            FM_KEYOFF(CH, SLOT4);
        break;
    }
    }
}

/* write a OPN register (0x30-0xff, 0x130-0x1ff) */
static void write_reg(int r, int v)
{
    uint8_t c = OPN_CHAN(r);
    if (c == 3)
        return; /* 0xX3,0xX7,0xXB,0xXF */
    if (r >= 0x100)
        c += 3;
    ch_t *CH = &fm.CH[c];
    slot_t *SLOT = &(CH->SLOT[OPN_SLOT(r)]);

    switch (r & 0xf0)
    {
    case 0x30: /* DET , MUL */
        set_det_mul(CH, SLOT, v);
        break;
    case 0x40: /* TL */
        set_tl(SLOT, v);
        break;
    case 0x50: /* KS, AR */
        set_ar_ksr(CH, SLOT, v);
        break;
    case 0x60: /* bit7 = AM ENABLE, DR */
        set_dr(SLOT, v);
        SLOT->AMmask = (v & 0x80) ? ~0u : 0;
        break;
    case 0x70: /* SR */
        set_sr(SLOT, v);
        break;
    case 0x80: /* SL, RR */
        set_sl_rr(SLOT, v);
        break;
    case 0x90: /* SSG-EG */
        SLOT->ssg = v & 0x0f;
        SLOT->ssgn = (v & 0x04) >> 1; /* bit 1 in ssgn = attack */
        break;
    case 0xa0:
        switch (OPN_SLOT(r))
        {
        case 0: /* 0xa0-0xa2 : FNUM1 */
        {
            const uint32_t fn = (((uint32_t)((fm.fn_h) & 7)) << 8) + (uint32_t)v;
            const uint8_t blk = fm.fn_h >> 3;
            CH->kcode = (uint8_t)((blk << 2) | opn_fktable[fn >> 7]);
            CH->fc = fn_table(fn * 2) >> (7 - blk);
            CH->block_fnum = ((uint32_t)blk << 11) | fn;
            CH->SLOT[SLOT1].Incr = -1;
            break;
        }
        case 1: /* 0xa4-0xa6 : FNUM2,BLK */
            fm.fn_h = v & 0x3f;
            break;
        case 2: /* 0xa8-0xaa : 3CH FNUM1 */
            if (r < 0x100)
            {
                const uint32_t fn = (((uint32_t)(fm.SL3.fn_h & 7)) << 8) + (uint32_t)v;
                const uint8_t blk = fm.SL3.fn_h >> 3;
                fm.SL3.kcode[c] = (uint8_t)((blk << 2) | opn_fktable[fn >> 7]);
                fm.SL3.fc[c] = fn_table(fn * 2) >> (7 - blk);
                fm.SL3.block_fnum[c] = ((uint32_t)blk << 11) | fn;
                fm.CH[2].SLOT[SLOT1].Incr = -1;
            }
            break;
        case 3: /* 0xac-0xae : 3CH FNUM2,BLK */
            if (r < 0x100)
                fm.SL3.fn_h = v & 0x3f;
            break;
        }
        break;
    case 0xb0:
        switch (OPN_SLOT(r))
        {
        case 0: /* 0xb0-0xb2 : FB,ALGO */
        {
            const int feedback = (v >> 3) & 7;
            CH->ALGO = v & 7;
            CH->FB = feedback ? feedback + 6 : 0;
            setup_connection(CH, c);
            break;
        }
        case 1: /* 0xb4-0xb6 : L , R , AMS , PMS */
            CH->pms = (v & 7) * 32;
            CH->ams = lfo_ams_depth_shift[(v >> 4) & 0x03];
            fm.pan[c * 2] = (v & 0x80) ? ~0u : 0;
            fm.pan[c * 2 + 1] = (v & 0x40) ? ~0u : 0;
            break;
        }
        break;
    }
}

/* --- ADPCM-A ----------------------------------------------------------------- */

static void NG_HOT(adpcma_calc_chan)(adpcma_t *ch)
{
    ch->now_step += ch->step;
    if (ch->now_step >= (1 << ADPCM_SHIFT))
    {
        uint32_t step = ch->now_step >> ADPCM_SHIFT;
        ch->now_step &= (1 << ADPCM_SHIFT) - 1;
        do
        {
            /* end check: the YM2610 compares the lower 20 bits only (the 4 MSBs
             * are the sample bank); 1 << 21 for the nibbles */
            if ((ch->now_addr & ((1 << 21) - 1)) == ((ch->end << 1) & ((1 << 21) - 1)))
            {
                ch->flag = 0;
                return;
            }
            uint8_t data;
            if (ch->now_addr & 1)
                data = ch->now_data & 0x0f;
            else
            {
                const uint32_t a = ch->now_addr >> 1;
                ch->now_data = a >= fm.va_size ? 0
                               : !fm.paged     ? fm.va[a]
                                               : paged_byte((int)(ch - fm.a), 0, a, ch->end, &ch->blk, &ch->bp);
                data = (ch->now_data >> 4) & 0x0f;
            }
            ch->now_addr++;

            ch->adpcm_acc += jedi_table[ch->adpcm_step + data];
            /* the 12-bit accumulator wraps (like the MSM5205), it does not saturate */
            ch->adpcm_acc &= 0xfff;
            if (ch->adpcm_acc & 0x800)
                ch->adpcm_acc |= ~0xfff;

            ch->adpcm_step += adpcma_step_inc[data & 7];
            if (ch->adpcm_step > 48 * 16)
                ch->adpcm_step = 48 * 16;
            else if (ch->adpcm_step < 0)
                ch->adpcm_step = 0;
        } while (--step);

        /* calc pcm * volume data */
        ch->adpcm_out = ((ch->adpcm_acc * ch->vol_mul) >> ch->vol_shift) & ~3;
    }
    *(ch->pan) += ch->adpcm_out;
}

static void adpcma_volume(adpcma_t *ch)
{
    const int volume = fm.adpcmTL + ch->IL;
    if (volume >= 63) /* This is correct, 63 = quiet */
    {
        ch->vol_mul = 0;
        ch->vol_shift = 0;
    }
    else
    {
        ch->vol_mul = (int8_t)(15 - (volume & 7)); /* so called 0.75 dB */
        ch->vol_shift = (uint8_t)(1 + (volume >> 3)); /* each -6 dB is close to divide by two */
    }
    ch->adpcm_out = ((ch->adpcm_acc * ch->vol_mul) >> ch->vol_shift) & ~3;
}

static void adpcma_write(int r, int v)
{
    fm.areg[r] = (uint8_t)v;
    switch (r)
    {
    case 0x00: /* DM,--,C5,C4,C3,C2,C1,C0 */
        for (int c = 0; c < 6; c++)
        {
            if (!((v >> c) & 1))
                continue;
            adpcma_t *ch = &fm.a[c];
            if (!(v & 0x80))
            {
                /* key on */
                ch->step = (uint32_t)((float)(1 << ADPCM_SHIFT) * ((float)fm.freqbase) / 3.0f);
                ch->now_addr = ch->start << 1;
                ch->now_step = 0;
                ch->adpcm_acc = 0;
                ch->adpcm_step = 0;
                ch->adpcm_out = 0;
                ch->flag = 1;
            }
            else
                ch->flag = 0; /* key off */
        }
        break;
    case 0x01: /* B0-5 = TL */
        fm.adpcmTL = (v & 0x3f) ^ 0x3f;
        for (int c = 0; c < 6; c++)
            adpcma_volume(&fm.a[c]);
        break;
    default:
    {
        const int c = r & 0x07;
        if (c >= 0x06)
            return;
        adpcma_t *ch = &fm.a[c];
        switch (r & 0x38)
        {
        case 0x08: /* B7=L,B6=R, B4-0=IL */
            ch->IL = (v & 0x1f) ^ 0x1f;
            ch->pan = &fm.out_adpcm[(v >> 6) & 0x03];
            adpcma_volume(ch);
            break;
        case 0x10:
        case 0x18:
            ch->start = ((uint32_t)(fm.areg[0x18 + c] * 0x0100 | fm.areg[0x10 + c]) << ADPCMA_ADDRESS_SHIFT);
            break;
        case 0x20:
        case 0x28:
            ch->end = ((uint32_t)(fm.areg[0x28 + c] * 0x0100 | fm.areg[0x20 + c]) << ADPCMA_ADDRESS_SHIFT);
            ch->end += (1 << ADPCMA_ADDRESS_SHIFT) - 1;
            break;
        }
    }
    }
}

/* --- ADPCM-B (delta-T, YM2610 mode: ROM, address shift 8) ------------------- */

static void deltat_write(int r, int v)
{
    deltat_t *d = &fm.b;
    if (r >= 0x10)
        return;
    d->reg[r] = (uint8_t)v;
    switch (r)
    {
    case 0x00:
        v |= 0x20;  /* the YM2610 always uses external memory */
        v &= ~0x40; /* and has no rec bit */
        d->portstate = v & (0x80 | 0x40 | 0x20 | 0x10 | 0x01);
        if (d->portstate & 0x80)
        {
            /* start */
            d->now_step = 0;
            d->acc = 0;
            d->prev_acc = 0;
            d->adpcml = 0;
            d->adpcmd = DELTAT_DELTA_DEF;
            d->now_data = 0;
        }
        d->now_addr = d->start << 1;
        if (d->portstate & 0x01)
            d->portstate = 0x00;
        break;
    case 0x01: /* L,R,-,-,SAMPLE,DA/AD,RAMTYPE,ROM */
        d->pan = &fm.out_delta[(v >> 6) & 0x03];
        break;
    case 0x02: /* Start Address L */
    case 0x03: /* Start Address H */
        d->start = (uint32_t)(d->reg[0x3] * 0x0100 | d->reg[0x2]) << 8;
        break;
    case 0x04: /* Stop Address L */
    case 0x05: /* Stop Address H */
        d->end = ((uint32_t)(d->reg[0x5] * 0x0100 | d->reg[0x4]) << 8) + 0xff;
        break;
    case 0x09: /* DELTA-N L */
    case 0x0a: /* DELTA-N H */
        d->delta = (uint32_t)(d->reg[0xa] * 0x0100 | d->reg[0x9]);
        d->step = (uint32_t)((double)d->delta * fm.freqbase);
        break;
    case 0x0b: /* Output level control (volume, linear): output_range 1 << 23 */
    {
        const int32_t oldvol = d->volume;
        d->volume = (v & 0xff) * ((1 << 23) / 256) / DELTAT_DECODE_RANGE;
        if (oldvol != 0)
            d->adpcml = (int32_t)((double)d->adpcml / (double)oldvol * (double)d->volume);
        break;
    }
    }
}

static void NG_HOT(deltat_calc)(void)
{
    deltat_t *d = &fm.b;
    d->now_step += d->step;
    if (d->now_step >= (1 << DELTAT_SHIFT))
    {
        uint32_t step = d->now_step >> DELTAT_SHIFT;
        d->now_step &= (1 << DELTAT_SHIFT) - 1;
        do
        {
            /* (no limit address on the YM2610) */
            if (d->now_addr == (d->end << 1))
            {
                if (d->portstate & 0x10)
                {
                    /* repeat start */
                    d->now_addr = d->start << 1;
                    d->acc = 0;
                    d->adpcmd = DELTAT_DELTA_DEF;
                    d->prev_acc = 0;
                }
                else
                {
                    d->portstate = 0;
                    d->adpcml = 0;
                    d->prev_acc = 0;
                    return;
                }
            }
            int data;
            if (d->now_addr & 1)
                data = d->now_data & 0x0f;
            else
            {
                const uint32_t a = d->now_addr >> 1;
                d->now_data = a >= fm.vb_size ? 0
                              : !fm.paged     ? fm.vb[a]
                                              : paged_byte(6, fm.vb_region, a, d->end, &d->blk, &d->bp);
                data = d->now_data >> 4;
            }
            d->now_addr++;
            /* the YM2610's address register is 24 bits wide (+1 for the nibbles) */
            d->now_addr &= ((1 << (24 + 1)) - 1);

            d->prev_acc = d->acc;
            d->acc += (deltat_tableB1[data] * d->adpcmd / 8);
            if (d->acc > DELTAT_DECODE_MAX)
                d->acc = DELTAT_DECODE_MAX;
            else if (d->acc < DELTAT_DECODE_MIN)
                d->acc = DELTAT_DECODE_MIN;
            d->adpcmd = (d->adpcmd * deltat_tableB2[data]) / 64;
            if (d->adpcmd > DELTAT_DELTA_MAX)
                d->adpcmd = DELTAT_DELTA_MAX;
            else if (d->adpcmd < DELTAT_DELTA_MIN)
                d->adpcmd = DELTAT_DELTA_MIN;
        } while (--step);
    }
    /* ElSemi's interpolator */
    d->adpcml = d->prev_acc * (int)((1 << DELTAT_SHIFT) - d->now_step);
    d->adpcml += (d->acc * (int)d->now_step);
    d->adpcml = (d->adpcml >> DELTAT_SHIFT) * (int)d->volume;
    *(d->pan) += d->adpcml;
}

/* --- The chip ------------------------------------------------------------------- */

void ng_fm_init(uint32_t clock, uint32_t rate, const uint8_t *va, uint32_t va_size, const uint8_t *vb,
                uint32_t vb_size)
{
    tables_init();
    memset(&fm, 0, sizeof(fm));
    fm.clock = clock;
    fm.rate = rate;
    fm.va = va;
    fm.va_size = va_size;
    fm.vb = vb ? vb : va;
    fm.vb_size = vb ? vb_size : va_size;
    if (!va && ng_vcache_on())
    {
        /* paged: B's own samples when vb_size, else A's */
        fm.paged = 1;
        fm.vb_region = vb_size != 0;
        fm.vb_size = vb_size ? vb_size : va_size;
    }
    for (int ch = 0; ch < 6; ch++)
        for (int s = 0; s < 4; s++)
            fm.CH[ch].SLOT[s].DT = fm.dt_tab[0];
    ng_fm_reset();
}

void ng_fm_reset(void)
{
    set_pres();
    ym_ssg_reset(&fm.ssg);
    fm.mode = 0;
    fm.eg_timer = 0;
    fm.eg_cnt = 0;
    fm.lfo_cnt = 0;
    fm.lfo_inc = 0;
    fm.LFO_AM = 0;
    fm.LFO_PM = 0;
    for (int c = 0; c < 6; c++)
    {
        fm.CH[c].fc = 0;
        fm.CH[c].pm_key = ~0u;
        for (int s = 0; s < 4; s++)
        {
            fm.CH[c].SLOT[s].ssg = 0;
            fm.CH[c].SLOT[s].ssgn = 0;
            fm.CH[c].SLOT[s].state = EG_OFF;
            fm.CH[c].SLOT[s].volume = MAX_ATT_INDEX;
            fm.CH[c].SLOT[s].vol_out = MAX_ATT_INDEX;
        }
    }
    /* reset the operators' parameters */
    for (int i = 0xb6; i >= 0xb4; i--)
    {
        write_reg(i, 0xc0);
        write_reg(i | 0x100, 0xc0);
    }
    for (int i = 0xb2; i >= 0x30; i--)
    {
        write_reg(i, 0);
        write_reg(i | 0x100, 0);
    }
    /* ADPCM-A */
    for (int i = 0; i < 6; i++)
    {
        adpcma_t *ch = &fm.a[i];
        memset(ch, 0, sizeof(*ch));
        ch->step = (uint32_t)((float)(1 << ADPCM_SHIFT) * ((float)fm.freqbase) / 3.0f);
        ch->pan = &fm.out_adpcm[OUTD_CENTER];
        ch->blk = ~0u;
    }
    memset(fm.areg, 0, sizeof(fm.areg));
    fm.adpcmTL = 0x3f;
    /* ADPCM-B */
    memset(&fm.b, 0, sizeof(fm.b));
    fm.b.pan = &fm.out_delta[OUTD_CENTER];
    fm.b.adpcmd = DELTAT_DELTA_DEF;
    fm.b.portstate = 0x20;
    fm.b.blk = ~0u;
}

void NG_HOT(ng_fm_write)(unsigned reg, uint8_t v)
{
    if (reg < 0x100)
    {
        switch (reg & 0xf0)
        {
        case 0x00: /* SSG */
            ym_ssg_write(&fm.ssg, (uint8_t)reg, v);
            break;
        case 0x10: /* ADPCM-B */
            if (reg <= 0x15 || (reg >= 0x19 && reg <= 0x1b))
                deltat_write((int)reg - 0x10, v);
            break;
        case 0x20: /* mode */
            write_mode((int)reg, v);
            break;
        default:
            write_reg((int)reg, v);
            break;
        }
    }
    else
    {
        const unsigned addr = reg & 0xff;
        if (addr < 0x30)
            adpcma_write((int)addr, v);
        else
            write_reg((int)(addr | 0x100), v);
    }
}

/* (in SRAM: core 1 runs it for every timer A write, see ssg_buf) */
void NG_HOT(ng_fm_timer_a)(void)
{
    if (!(fm.mode & 0x80))
        return;
    /* CSM: all key on then off (only the operators that were off) */
    ch_t *CH = &fm.CH[2];
    static const int slots[4] = {SLOT1, SLOT2, SLOT3, SLOT4};
    for (int i = 0; i < 4; i++)
        if (!CH->SLOT[slots[i]].key)
        {
            FM_KEYON(CH, slots[i]);
            FM_KEYOFF(CH, slots[i]);
        }
}

static inline int32_t clamp16(int32_t v)
{
    return v < MINOUT ? MINOUT : v > MAXOUT ? MAXOUT : v;
}

static void NG_HOT(render_chunk)(int16_t *out, int n, int fm_gain_q12, int ssg_gain_q12)
{
    ch_t *cch0 = &fm.CH[1], *cch1 = &fm.CH[2], *cch2 = &fm.CH[4], *cch3 = &fm.CH[5];

    /* refresh PG and EG */
    refresh_fc_eg_chan(cch0);
    if (fm.mode & 0xc0)
    {
        /* 3SLOT MODE */
        if (cch1->SLOT[SLOT1].Incr == -1)
        {
            refresh_fc_eg_slot(&cch1->SLOT[SLOT1], (int)fm.SL3.fc[1], fm.SL3.kcode[1]);
            refresh_fc_eg_slot(&cch1->SLOT[SLOT2], (int)fm.SL3.fc[2], fm.SL3.kcode[2]);
            refresh_fc_eg_slot(&cch1->SLOT[SLOT3], (int)fm.SL3.fc[0], fm.SL3.kcode[0]);
            refresh_fc_eg_slot(&cch1->SLOT[SLOT4], (int)cch1->fc, cch1->kcode);
        }
    }
    else
        refresh_fc_eg_chan(cch1);
    refresh_fc_eg_chan(cch2);
    refresh_fc_eg_chan(cch3);

    {
        /* a word at a time, here in SRAM (volatile: GCC would call memset,
         * in flash: core 1 fetching it behind core 0's PSRAM traffic, the
         * Neo Geo CD's above all, entered the HDMI driver's IRQ too late) */
        volatile uint32_t *z = (volatile uint32_t *)(void *)ssg_buf;
        for (int i = 0; i < (n + 1) / 2; i++)
            z[i] = 0;
    }
    ym_ssg_render(&fm.ssg, ssg_buf, n, 16384); /* half: three channels at full volume fit */

    for (int i = 0; i < n; i++)
    {
        advance_lfo();

        fm.out_adpcm[OUTD_LEFT] = fm.out_adpcm[OUTD_RIGHT] = fm.out_adpcm[OUTD_CENTER] = 0;
        fm.out_delta[OUTD_LEFT] = fm.out_delta[OUTD_RIGHT] = fm.out_delta[OUTD_CENTER] = 0;
        fm.out_fm[1] = fm.out_fm[2] = fm.out_fm[4] = fm.out_fm[5] = 0;

        /* advance envelope generator */
        fm.eg_timer += fm.eg_timer_add;
        while (fm.eg_timer >= fm.eg_timer_overflow)
        {
            fm.eg_timer -= fm.eg_timer_overflow;
            fm.eg_cnt++;
            advance_eg_channel(&cch0->SLOT[SLOT1]);
            advance_eg_channel(&cch1->SLOT[SLOT1]);
            advance_eg_channel(&cch2->SLOT[SLOT1]);
            advance_eg_channel(&cch3->SLOT[SLOT1]);
        }

        chan_calc(cch0, 1);
        chan_calc(cch1, 2);
        chan_calc(cch2, 4);
        chan_calc(cch3, 5);

        if (fm.b.portstate & 0x80)
            deltat_calc();
        for (int j = 0; j < 6; j++)
            if (fm.a[j].flag)
                adpcma_calc_chan(&fm.a[j]);

        int32_t lt = fm.out_adpcm[OUTD_LEFT] + fm.out_adpcm[OUTD_CENTER];
        int32_t rt = fm.out_adpcm[OUTD_RIGHT] + fm.out_adpcm[OUTD_CENTER];
        lt += (fm.out_delta[OUTD_LEFT] + fm.out_delta[OUTD_CENTER]) >> 9;
        rt += (fm.out_delta[OUTD_RIGHT] + fm.out_delta[OUTD_CENTER]) >> 9;
        lt += ((fm.out_fm[1] >> 1) & (int32_t)fm.pan[2]); /* the shift right was verified on real chip */
        rt += ((fm.out_fm[1] >> 1) & (int32_t)fm.pan[3]);
        lt += ((fm.out_fm[2] >> 1) & (int32_t)fm.pan[4]);
        rt += ((fm.out_fm[2] >> 1) & (int32_t)fm.pan[5]);
        lt += ((fm.out_fm[4] >> 1) & (int32_t)fm.pan[8]);
        rt += ((fm.out_fm[4] >> 1) & (int32_t)fm.pan[9]);
        lt += ((fm.out_fm[5] >> 1) & (int32_t)fm.pan[10]);
        rt += ((fm.out_fm[5] >> 1) & (int32_t)fm.pan[11]);
        lt = clamp16(lt);
        rt = clamp16(rt);

        const int32_t ssg = ssg_buf[i] * ssg_gain_q12;
        out[2 * i] = (int16_t)clamp16((lt * fm_gain_q12 + ssg) >> 12);
        out[2 * i + 1] = (int16_t)clamp16((rt * fm_gain_q12 + ssg) >> 12);
    }
}

void NG_HOT(ng_fm_render)(int16_t *out, int n, int fm_gain_q12, int ssg_gain_q12)
{
    while (n > 0)
    {
        const int k = n < SSG_CHUNK ? n : SSG_CHUNK;
        render_chunk(out, k, fm_gain_q12, ssg_gain_q12);
        out += 2 * k;
        n -= k;
    }
}
