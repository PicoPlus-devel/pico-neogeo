/*
 * The machine's state and what the core's files share; not part of the API
 * (ng.h).
 */
#ifndef NG_INTERNAL_H
#define NG_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ng.h"
#include "ng_bus.h"
#include "ng_port.h"
#include "z80.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The frame (ng.h): line k of the frame is line (240 + k) % 264 of the
 * screen. Events at fixed times in it, in 68000 cycles from its start: */
#define NG_FRAME_LINE0 240
#define NG_T_VBLANK_IRQ 29u    /* line 240, 58 master clocks in */
#define NG_T_VBLANK_RELOAD 573u /* line 240, 1146 master clocks in */
#define NG_T_ANIM (16u * NG_LINE_CYCLES) /* line 256 (VSSTART) */

/* the screen line of the frame's line k */
/* ng_fetch.c: chains of copies of the sprites' rows (8 bytes each) into
 * SRAM (see there) */
#define NG_FETCH_MAX 96
int ng_fetch_init(void);
void ng_fetch_reset(void);
uint32_t ng_fetch_src(const uint8_t *p, uint32_t ofs);
void ng_fetch_kick(uint32_t *dst, const uint32_t *srcs, int n);
int ng_fetch_busy(void);
const uint32_t *ng_fetch_landed(void);

static inline int ng_vpos_of(int k)
{
    int v = NG_FRAME_LINE0 + k;
    return v >= NG_LINES ? v - NG_LINES : v;
}

/* the hc259 system latch's outputs (0x3a0000) */
#define NG_LATCH_SHADOW 0x01
#define NG_LATCH_CART_VECTORS 0x02
#define NG_LATCH_CARD_LOCK1 0x04   /* set: the memory card is write protected */
#define NG_LATCH_CARD_UNLOCK2 0x08 /* clear: the memory card is write protected */
#define NG_LATCH_CARD_REGSEL 0x10  /* clear: the card's attribute area (none: 0xff) */
#define NG_LATCH_CART_FIX 0x20     /* MVS: set, the cartridge's fix tiles and M1; clear, the BIOS's (sfix, sm1) */
#define NG_LATCH_SRAM_UNLOCK 0x40  /* MVS: set, the backup RAM written */
#define NG_LATCH_PALBANK 0x80

/* ng_rtc.c: the MVS's calendar clock, NEC's uPD4990A */
typedef struct
{
    uint64_t t0;      /* when the wave was set (68000 cycles) */
    uint32_t per_min; /* toggles a minute from t0 (the first at t0), 0: still */
    uint8_t level0;   /* the level before t0 */
} ng_wave_t;

typedef struct
{
    uint8_t shift[7]; /* the shift register (0-5) and the command register (6) */
    uint8_t c;        /* the command last given */
    uint8_t clk, stb, din;
    uint8_t testmode, held, running, dout_pulse;
    uint8_t sec, min, hour, day, month, wday, year; /* binary; year 0-99 */
    uint64_t next_sec; /* the next second, while running */
    ng_wave_t tp, dout;
} ng_rtc_t;

void ng_rtc_write(unsigned v); /* bit 0 DATA IN, 1 CLK, 2 STB */
unsigned ng_rtc_read(void);    /* bit 6 TP, 7 DATA OUT */
void ng_rtc_power_on(void);

/* ng_prot.c: the protection chips (ng_rom_t.prot), on the slow side of the
 * bus in 0x200000-0x2fffff */
void ng_prot_power_on(void);
void ng_prot_reset(void);
void ng_prot_pages(void);
unsigned ng_prot_r16(unsigned a);
int ng_prot_w16(unsigned a, unsigned v, unsigned mask); /* 0: not the chip's */
/* ng.c: the bank window from byte base of the program (a chip's) */
void ng_set_bank_base(uint32_t base);

/* The video RAM's layout (see ng_t.vram): word addresses */
#define NG_VR_SCB1_END 0x5f40u /* 381 sprites x 64 */
#define NG_VR_FIX 0x7000u
#define NG_VR_FIX_END 0x7600u
#define NG_VR_HI 0x8000u
#define NG_VR_HI_END 0x8700u
#define NG_VRAM_HOT (NG_VR_SCB1_END + (NG_VR_FIX_END - NG_VR_FIX) + (NG_VR_HI_END - NG_VR_HI))
/* where the fix map and SCB2-4 are in ng_t.vram */
#define NG_VR_FIX_AT(a) (NG_VR_SCB1_END + ((a) - NG_VR_FIX))
#define NG_VR_HI_AT(a) (NG_VR_SCB1_END + (NG_VR_FIX_END - NG_VR_FIX) + ((a) - NG_VR_HI))

typedef struct
{
    ng_rom_t rom;

    /* --- the 68000 */
    uint16_t ram[0x8000]; /* 0x100000-0x10ffff */
    uint32_t bank_base;   /* the program's bank at 0x200000 */
    uint32_t ct0_sr;      /* ng_prot.c: PRO-CT0's shift register */
    uint16_t sma_rng;     /* the SMA's random numbers */
    uint8_t latch;        /* NG_LATCH_* */
    uint8_t card_bank;
    uint8_t *memcard;        /* NG_MEMCARD_BYTES, NULL: no card (ng_set_memcard) */
    uint8_t memcard_written; /* changed since ng_memcard_written() */
    /* the MVS (ng_rom_t.mvs) */
    uint16_t *backup;        /* NG_BACKUP_WORDS (ng_set_backup_ram) */
    uint8_t backup_written;  /* changed since ng_backup_written() */
    uint32_t backup_sectors[NG_BACKUP_SECTORS / 32]; /* changed since ng_backup_sectors() */
    uint8_t dips;            /* the DIP switches on (ng_set_dips) */
    uint64_t wd_kick;        /* the watchdog's last kick (68000 cycles) */
    ng_rtc_t rtc;
    /* the fix layer's tiles shown: the cartridge's, or the MVS BIOS's */
    const uint8_t *fix;
    uint32_t fix_mask;
    uint8_t irq1, irq2, irq3; /* pending: vblank, raster, at start */
    uint8_t irq2ctrl;         /* bits 4-7 of REG_LSPCMODE */
    uint32_t display_counter;
    int64_t irq2_at; /* the raster timer's expiry (68000 cycles), -1: none */
    uint32_t inputs;

    /* the time, in 68000 cycles from power on */
    uint64_t frame_t0; /* the start of the frame */
    uint64_t slice_t0; /* the start of the 68000's run now, if in_cpu */
    uint64_t tcur;     /* where the 68000 is, between its runs */
    uint8_t in_cpu;

    /* --- the LSPC */
    /* The video RAM, 0x8800 words, as NG_VRAM_HOT words in SRAM - what the
     * drawing reads: the sprites' tile maps (SCB1) of the 381 sprites the
     * chip shows, the fix layer's map with its bank bits (0x7000-0x75ff), the
     * sprites' size, position and shrink (SCB2-4) and the line lists
     * (0x8000-0x86ff) - and NG_VRAM_COLD words elsewhere (PSRAM on a board):
     * the maps of sprites 381-447 (0x5f40-0x6fff), 0x7600-0x7fff and
     * 0x8700-0x87ff, which only the 68000 reads, through the port. */
    uint16_t vram[NG_VRAM_HOT];
    uint16_t *vram_cold;
    uint16_t vram_addr, vram_mod, vram_buf;
    uint8_t vram_latched; /* vram_buf taken (else it is taken when read: ng_vram_read_buffer()) */
    uint8_t sprites_moved; /* SCB3 written since the line lists were set up */
    uint16_t *pal; /* NG_PALETTE_WORDS, as the 68000 wrote it, both banks (ng_set_palette_ram) */
    uint16_t pens[0x1000]; /* RGB555: the bank shown, shadowed when the latch says so */
    uint8_t anim_speed, anim_disabled, anim_counter, anim_frame_counter;
    /* The line starts (k = 1 .. NG_LINES of a frame), counted from the
     * start: vid_base is this frame's first, vid_post the next one due that
     * is not handed over yet, vid_done the next one the drawer processes.
     * Drawn inline, the two are the same after each ng_video_advance(); on
     * another core (ng_set_draw_async) only the drawer writes vid_done. */
    uint32_t vid_base;
    volatile uint32_t vid_post, vid_listed, vid_claim, vid_done;
    /* with the rows fetched ahead (ng_set_sprite_fetch): vid_fetched (F
     * done), fetch_kicked (the chains started or skipped, in order),
     * fetch_chain (the line start of the chain started last) */
    volatile uint32_t vid_fetched, fetch_kicked, fetch_chain;
    void (*draw_wait)(void); /* async: until vid_done == vid_post */
    void (*draw_tick)(void); /* async, the host's tests: after line starts are handed over */
    uint8_t draw_on;
    void (*row_hook)(int row);
    void (*row_drawn)(int row);
    uint16_t *fb;
    int fb_stride;
    uint32_t c_mask; /* the sprites' graphics address mask (in pixels) */

    /* --- the sound side: the Z80 and the YM2610's timers and flags */
    z80_t z80;
    uint8_t z80_ram[0x800];
    uint8_t zbank[4];
    /* the Z80's hot pages (ng.c, zhot_update): the 256-byte pages of M1 it
     * fetches most, copied into SRAM */
    struct
    {
        uint8_t *slots;    /* nslots x 256 bytes */
        uint8_t *slot_of;  /* per page of M1: its slot + 1, or 0; bit 7: wanted */
        uint32_t *count;   /* per page of the Z80's map: the opcodes fetched */
        uint32_t *page;    /* per slot: the page of M1 in it, or UINT32_MAX */
        uint32_t *want;    /* per slot: the pages chosen (zhot_update) */
        int nslots;
        int frames;
    } zhot;
    uint8_t sound_latch, sound_pending, sound_reply, nmi_enabled;
    uint64_t z_base; /* the Z80's time is z_base - z80.icount (Z80 cycles) */

    /* --- the Neo Geo CD (ng_rom_t.cd; ng_cd.c) */
    struct
    {
        ng_cd_t mem;          /* as ng_start_cd() was given it */
        int kind;             /* NG_CD_BIOS_* */
        uint8_t video;        /* NG_CDV_*: the picture's parts shown */
        uint8_t irq;          /* pending: NG_CD_IRQ_* */
        uint8_t vbl_pending;  /* the vblank interrupt held back (FF0004) */
        uint8_t z80_enabled;  /* FF0183 written non-zero: the Z80's NMI delivered */
        uint8_t z80_held;     /* FF0183 written 0: the Z80 held in reset */
        uint8_t z80_busreq;   /* the 68000 holds the Z80's bus (FF0127): the Z80 stopped */
        uint8_t wd_on;        /* FF016F: the watchdog on */
        uint8_t spr_written;  /* the sprites' graphics written this frame (ng_run_frame()) */
        uint64_t next;        /* the sector timer's next tick (68000 cycles) */
    } cd;

    ng_stats_t stats;
} ng_t;

extern ng_t ng;

/* The board's stats build (NG_PROFILE): cycles spent per part, from the
 * platform's cycle counter, ng_cycles(). ng_prof[NG_PROF_DRAW] the rows'
 * drawing, [NG_PROF_LIST] the sprites' lists of the lines, [NG_PROF_Z80] the
 * Z80 and the YM2610's timers. The rest of a frame is the 68000's. */
#if NG_PROFILE
uint32_t ng_cycles(void);
extern uint32_t ng_prof[4];
#define NG_PROF_BEGIN() const uint32_t ng_prof_t0 = ng_cycles()
#define NG_PROF_END(i) (ng_prof[i] += ng_cycles() - ng_prof_t0)
#else
#define NG_PROF_BEGIN() ((void)0)
#define NG_PROF_END(i) ((void)0)
#endif

/* the 68000's time now, from power on */
static inline uint64_t ng_now(void)
{
    extern int m68k_cycles_run(void);
    return ng.in_cpu ? ng.slice_t0 + (uint64_t)m68k_cycles_run() : ng.tcur;
}

/* ng_cd.c: the Neo Geo CD's chips. Its picture's parts (ng.cd.video): */
#define NG_CDV_VIDEO 0x01 /* FF0119: the picture on (else black) */
#define NG_CDV_SPR 0x02   /* FF0111 clear: the sprites drawn */
#define NG_CDV_FIX 0x04   /* FF0115 clear: the fix layer drawn */
#define NG_CD_IRQ_DECODER 0x01      /* a sector decoded: vector 21 */
#define NG_CD_IRQ_COMMUNICATION 0x02 /* the drive's tick: vector 22 */
void ng_cd_power_on(void);
void ng_cd_reset(void);
/* 0xd00000-0xffffff (the transfer area, the CD's registers) */
unsigned ng_cd_read16(unsigned a);
unsigned ng_cd_read8(unsigned a);
void ng_cd_write16(unsigned a, unsigned v);
void ng_cd_write8(unsigned a, unsigned v);
/* the sector timer's tick, due at ng.cd.next */
void ng_cd_tick(void);
void ng_cd_frame_end(uint64_t t);
/* the level 2 interrupt taken: its vector (21 or 22) */
int ng_cd_irq_ack(void);
/* FF0004 holds the vblank interrupt back */
int ng_cd_vbl_masked(void);
/* the program's RAM: the word at a (< 0x200000), 0x100000-0x10ffff ng.ram */
static inline uint16_t *ng_cd_prg(uint32_t a)
{
    a &= 0x1ffffeu;
    return (a >> 16) == 0x10 ? &ng.ram[(a & 0xffffu) >> 1] : &ng.cd.mem.prg[a >> 1];
}
/* ng.c, for ng_cd.c */
void ng_update_irq(void);
void ng_sound_sync_now(void);
void ng_cd_z80_reset_line(int asserted); /* FF0183 */
void ng_cd_z80_busreq(int held);         /* FF0127 / FF0147 */

/* ng_video.c */
void ng_video_init(void);
void ng_video_reset(void);
/* the drawing up to the 68000's time now: the line starts passed since the
 * last call drawn and listed (to be called before a write that changes the
 * picture) */
void ng_video_sync(void);
void ng_video_advance(void);
int ng_video_next_k(void);
/* at the frame's end: the rest of its lines */
void ng_video_frame_end(void);
void ng_vram_clear(void);
void ng_vram_addr_w(uint16_t v);
void ng_vram_data_w(uint16_t v);
uint16_t ng_vram_read_buffer(void);
void ng_vram_mod_w(uint16_t v);
void ng_palette_w(unsigned offset, uint16_t v, uint16_t mask);
void ng_palette_refresh(void); /* the bank or the shadow changed */
void ng_anim_tick(void);

/* ng_ym.c: the YM2610 as the Z80 sees it (the timers and the flags), and
 * its register log. Times in Z80 cycles from power on. */
void ng_ym_reset(uint64_t t); /* t 0: power on */
uint8_t ng_ym_read(unsigned port, uint64_t t, int *timed);
void ng_ym_write(unsigned port, uint8_t data, uint64_t t);
/* the timers' expiries up to t; returns the IRQ line */
int ng_ym_advance(uint64_t t);
/* the next timer expiry after t (UINT64_MAX: none) */
uint64_t ng_ym_next_event(void);
void ng_ym_frame_end(uint64_t z_frame_end);

#ifdef __cplusplus
}
#endif

#endif
