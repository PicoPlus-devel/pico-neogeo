/*
 * The Neo Geo CD's own chips (ng.h's ng_start_cd()): the CD's registers at
 * 0xff0000, the transfer area at 0xe00000 (the 68000's window into the
 * sprites', the samples', the Z80's and the fix layer's RAM), the DMA, the
 * drive's communication and its sector timer, and the LC8951, the CD-ROM
 * decoder with its 64 KB sector buffer.
 *
 * Taken from Geolith (geo_cd.c and geo_lc8951.c, libretro/geolith-libretro
 * b165a0df), under its licence below; changed for this core: the memory is
 * the front end's (ng_cd_t), the sprites' graphics and the fix tiles are kept
 * in the drawing's form (converted as written and read back), the program's
 * RAM at 0x100000-0x10ffff is ng.ram, the sector timer is an event of the
 * frame (ng.cd.next) instead of a counter run per instruction, and the disc is
 * read through ng_cd_disc_t.
 *
 * Copyright (c) 2026 Romain Tisserand
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *
 * 1. Redistributions of source code must retain the above copyright notice, this
 *    list of conditions and the following disclaimer.
 *
 * 2. Redistributions in binary form must reproduce the above copyright notice,
 *    this list of conditions and the following disclaimer in the documentation
 *    and/or other materials provided with the distribution.
 *
 * 3. Neither the name of the copyright holder nor the names of its
 *    contributors may be used to endorse or promote products derived from
 *    this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
 * DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
 * SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
 * CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
 * OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */
#include "ng_internal.h"

#include "musashi/m68k.h"

/* --- The LC8951 ------------------------------------------------------------------ */

/* IFSTAT (active low: a clear bit is pending) */
#define LC_IFSTAT_CMDI 0x80
#define LC_IFSTAT_DTEI 0x40
#define LC_IFSTAT_DECI 0x20
#define LC_IFSTAT_DTBSY 0x08
/* IFCTRL */
#define LC_IFCTRL_DECIEN 0x20
#define LC_IFCTRL_DOUTEN 0x02
/* CTRL0 */
#define LC_CTRL0_DECEN 0x80
#define LC_CTRL0_AUTORQ 0x10
/* CTRL1 */
#define LC_CTRL1_MODRQ 0x08
#define LC_CTRL1_FORMRQ 0x04
#define LC_CTRL1_SHDREN 0x01

#define SECTOR_RAW 2352u
#define SECTOR_DATA 2048u
_Static_assert(NG_CD_DATA_BYTES == SECTOR_DATA, "ng_cd_t.data holds a data sector");

static struct
{
    uint8_t regptr;
    uint16_t wal;  /* where the next sector's header goes */
    uint16_t ptl;  /* where the last sector's header went */
    uint16_t dacl; /* the DMA's read position */
    uint8_t ctrl0, ctrl1, ifstat, ifctrl;
    uint16_t dbc; /* the transfer's length - 1 */
    uint8_t head[4];
    uint8_t stat0, stat1, stat2, stat3;
    uint8_t decoder_enabled;
    uint8_t protection_bypassed;
} lc;

static inline uint8_t to_bcd(unsigned v)
{
    return (uint8_t)(((v / 10) << 4) | (v % 10));
}

static inline unsigned from_bcd(uint8_t v)
{
    return (v >> 4) * 10u + (v & 0x0fu);
}

static void lba_to_msf(uint32_t lba, uint8_t *m, uint8_t *s, uint8_t *f)
{
    *m = (uint8_t)(lba / (60 * 75));
    *s = (uint8_t)((lba / 75) % 60);
    *f = (uint8_t)(lba % 75);
}

static void lc_reset(void)
{
    memset(&lc, 0, sizeof(lc));
    lc.ifstat = 0xff;
    lc.wal = 0x0930;
}

/* into the 64 KB ring at pos */
static void lc_buffer_write(uint16_t pos, const uint8_t *data, uint32_t len)
{
    uint8_t *buf = ng.cd.mem.sectors;
    const uint32_t first = 0x10000u - pos;
    if (len <= first)
        memcpy(&buf[pos], data, len);
    else
    {
        memcpy(&buf[pos], data, first);
        memcpy(buf, data + first, len - first);
    }
}

/* The copy protection (wiki.neogeodev.org, Copy_protection): CPY.TXT starts
 * "Copyright by SNK"; a letter changed fails its checksum, which passes the
 * first check, and turns a BEQ into a BNE, which passes the second. */
static int protection_bypass(uint8_t *sector)
{
    if (sector[64] == 'g' && !memcmp(sector, "Copyright by SNK", 16))
    {
        sector[64] = 'f';
        return 1;
    }
    return 0;
}

/* a data sector decoded into the buffer */
static void lc_sector_decoded(uint32_t lba)
{
    if (!lc.decoder_enabled)
        return;
    uint8_t m, s, f;
    lba_to_msf(lba + 150, &m, &s, &f);
    lc.head[0] = to_bcd(m);
    lc.head[1] = to_bcd(s);
    lc.head[2] = to_bcd(f);
    lc.head[3] = 0x01; /* mode 1 */
    /* the header and the 2048 bytes at WAL; the BIOS reads PTL and sets DAC
     * to PTL + 4, DBC to 0x7ff */
    lc_buffer_write(lc.wal, lc.head, 4);
    uint8_t *const sector = ng.cd.mem.data; /* NG_CD_DATA_BYTES = SECTOR_DATA */
    if (!ng.cd.mem.disc || !ng.cd.mem.disc->read_data(lba, sector))
        memset(sector, 0, SECTOR_DATA);
    if (!lc.protection_bypassed)
        lc.protection_bypassed = (uint8_t)protection_bypass(sector);
    lc_buffer_write((uint16_t)(lc.wal + 4), sector, SECTOR_DATA);
    lc.ptl = lc.wal;
    lc.wal = (uint16_t)(lc.wal + SECTOR_RAW);
    lc.stat0 = 0x80; /* CRCOK */
    lc.stat1 = 0;
    if (lc.ctrl0 & LC_CTRL0_AUTORQ)
        lc.stat2 = lc.ctrl1 & LC_CTRL1_MODRQ;
    else
        lc.stat2 = lc.ctrl1 & (LC_CTRL1_MODRQ | LC_CTRL1_FORMRQ);
    lc.stat3 = 0;
    lc.ifstat &= (uint8_t)~LC_IFSTAT_DECI;
}

static void lc_next_reg(void)
{
    if (lc.regptr > 0)
    {
        lc.regptr = (lc.regptr + 1) & 0x0f;
        if (lc.regptr == 0)
            lc.regptr = 1;
    }
}

static uint8_t lc_reg_read(void)
{
    const uint8_t reg = lc.regptr;
    lc_next_reg();
    const int hdr = !(lc.ctrl1 & LC_CTRL1_SHDREN);
    switch (reg)
    {
    case 0x01:
        return lc.ifstat;
    case 0x02:
        return lc.dbc & 0xff;
    case 0x03:
        return (lc.dbc >> 8) & 0x0f;
    case 0x04:
    case 0x05:
    case 0x06:
    case 0x07:
        return hdr ? lc.head[reg - 4] : 0;
    case 0x08:
        return lc.ptl & 0xff;
    case 0x09:
        return lc.ptl >> 8;
    case 0x0a:
        return lc.wal & 0xff;
    case 0x0b:
        return lc.wal >> 8;
    case 0x0c:
        return lc.stat0;
    case 0x0d:
        return lc.stat1;
    case 0x0e:
        return lc.stat2;
    case 0x0f:
        lc.ifstat |= LC_IFSTAT_DECI; /* STAT3 read: DECI acknowledged */
        return lc.stat3;
    default:
        return 0;
    }
}

static void lc_reg_write(uint8_t v)
{
    const uint8_t reg = lc.regptr;
    lc_next_reg();
    switch (reg)
    {
    case 0x01:
        lc.ifctrl = v;
        break;
    case 0x02:
        lc.dbc = (uint16_t)((lc.dbc & 0xff00) | v);
        break;
    case 0x03:
        lc.dbc = (uint16_t)((lc.dbc & 0x00ff) | ((v & 0x0f) << 8));
        break;
    case 0x04:
        lc.dacl = (uint16_t)((lc.dacl & 0xff00) | v);
        break;
    case 0x05:
        lc.dacl = (uint16_t)((lc.dacl & 0x00ff) | (v << 8));
        break;
    case 0x06: /* DTRG */
        if (lc.ifctrl & LC_IFCTRL_DOUTEN)
            lc.ifstat &= (uint8_t)~LC_IFSTAT_DTBSY;
        break;
    case 0x07: /* DTACK */
        lc.ifstat |= LC_IFSTAT_DTEI;
        break;
    /* the write side's 0x08-0x0e are not the read side's */
    case 0x08:
        lc.wal = (uint16_t)((lc.wal & 0xff00) | v);
        break;
    case 0x09:
        lc.wal = (uint16_t)((lc.wal & 0x00ff) | (v << 8));
        break;
    case 0x0a:
        lc.ctrl0 = v;
        lc.decoder_enabled = (v & LC_CTRL0_DECEN) ? 1 : 0;
        break;
    case 0x0b:
        lc.ctrl1 = v;
        break;
    case 0x0c:
        lc.ptl = (uint16_t)((lc.ptl & 0xff00) | v);
        break;
    case 0x0d:
        lc.ptl = (uint16_t)((lc.ptl & 0x00ff) | (v << 8));
        break;
    case 0x0f:
        lc_reset();
        break;
    default:
        break;
    }
}

static void lc_end_transfer(void)
{
    lc.ifstat |= LC_IFSTAT_DTBSY;
    lc.dacl = (uint16_t)(lc.dacl + lc.dbc + 1);
    lc.dbc = 0;
    lc.ifstat &= (uint8_t)~LC_IFSTAT_DTEI;
}

/* --- The machine's RAM, as the 68000 and the DMA write it ------------------------- */

static uint8_t reg_transarea; /* 0 sprites, 1 samples, 4 Z80, 5 fix */
static uint8_t spr_bank, pcm_bank;
static uint8_t busreq_spr, busreq_pcm, busreq_fix;

/* The samples' fills, set a piece at a time: the BIOS fills both banks
 * (1 MB) before each large load, which at once was a frame of 71-76 ms on
 * the board (PSRAM, through the cache: ~70 ns a byte). A piece a fill
 * covers whole is only marked; it is set before the 68000 or a DMA reads
 * or writes in it, and otherwise one a frame (ng_cd_frame_end(): 16 KB,
 * about 1.1 ms, all of them in 64 frames). The sound reads the samples
 * unlocked, as it does while a DMA writes them. */
#define PCM_PIECE 0x4000u
#define PCM_PIECES (NG_CD_PCM_BYTES / PCM_PIECE)
_Static_assert(PCM_PIECES == 64, "one bit a piece in pcm_due");
static uint64_t pcm_due; /* the pieces still to be set: bit i, piece i */
static uint8_t pcm_due_val[PCM_PIECES];

static void pcm_settle(unsigned i)
{
    memset(&ng.cd.mem.pcm[i * PCM_PIECE], pcm_due_val[i], PCM_PIECE);
    pcm_due &= ~((uint64_t)1 << i);
}

/* before byte `at` of the samples is read or written */
static inline void pcm_touch(uint32_t at)
{
    if (pcm_due && (pcm_due >> (at / PCM_PIECE) & 1u))
        pcm_settle(at / PCM_PIECE);
}

/* n bytes from `at` set to v (inside the 1 MB) */
static void pcm_fill(uint32_t at, uint32_t n, uint8_t v)
{
    while (n)
    {
        const unsigned i = at / PCM_PIECE;
        const uint32_t in = at % PCM_PIECE;
        const uint32_t k = PCM_PIECE - in < n ? PCM_PIECE - in : n;
        if (k == PCM_PIECE)
        {
            pcm_due |= (uint64_t)1 << i;
            pcm_due_val[i] = v;
        }
        else
        {
            pcm_touch(at);
            memset(&ng.cd.mem.pcm[at], v, k);
        }
        at += k;
        n -= k;
    }
}

void ng_cd_pcm_settle(void)
{
    while (pcm_due)
        pcm_settle((unsigned)__builtin_ctzll(pcm_due));
}

/* the samples' byte that the transfer area's address a stands for */
static inline uint32_t pcm_at(unsigned a)
{
    const uint32_t at = ((uint32_t)pcm_bank << 19) + ((a >> 1) & 0x7ffffu);
    pcm_touch(at);
    return at;
}

#define AREA_SPR 0
#define AREA_PCM 1
#define AREA_Z80 4
#define AREA_FIX 5

/* bit i of v to bit 4i, and back */
static inline uint32_t spread8(uint32_t v)
{
    v = (v | v << 12) & 0x000f000fu;
    v = (v | v << 6) & 0x03030303u;
    return (v | v << 3) & 0x11111111u;
}

static inline uint32_t gather8(uint32_t v)
{
    v &= 0x11111111u;
    v = (v | v >> 3) & 0x03030303u;
    v = (v | v >> 6) & 0x000f000fu;
    return (v | v >> 12) & 0xffu;
}

/* The sprites' RAM: the 68000's words, kept in host order, are Darksoft's
 * crom0 (MAME's transfer_w swizzle: the 68000's bytes 0-3 of a group are
 * planes 1, 0, 3, 2), so a word at offset a is planes (a & 2) and (a & 2) + 1
 * of 8 pixels of a row of a tile - the right half at 4 * row, the left at
 * 0x40 + 4 * row - and goes into the 4 bytes ng_c_pack() makes of that half
 * row. */
static inline uint32_t *spr_half(uint32_t a)
{
    const uint32_t t = a & 0x7f;
    return (uint32_t *)(void *)&ng.cd.mem.spr[(a & 0x3fff80u) + 8 * ((t & 0x3f) >> 2) + (t >= 0x40 ? 0 : 4)];
}

static void spr_w16(uint32_t a, uint16_t v)
{
    ng.cd.spr_written = 1;
    uint32_t *w = spr_half(a);
    const unsigned p = a & 2;
    *w = (*w & ~(0x33333333u << p)) | ((spread8(v & 0xffu) | spread8(v >> 8) << 1) << p);
}

static uint16_t spr_r16(uint32_t a)
{
    const uint32_t w = *spr_half(a);
    const unsigned p = a & 2;
    return (uint16_t)(gather8(w >> p) | gather8(w >> (p + 1)) << 8);
}

/* the byte at the 68000's address a: the word's high byte (a even) is plane
 * (a & 2) + 1 */
static unsigned spr_plane(uint32_t a)
{
    return (a & 2) | ((a & 1) ^ 1);
}

static void spr_w8(uint32_t a, uint8_t v)
{
    ng.cd.spr_written = 1;
    uint32_t *w = spr_half(a);
    const unsigned p = spr_plane(a);
    *w = (*w & ~(0x11111111u << p)) | spread8(v) << p;
}

static uint8_t spr_r8(uint32_t a)
{
    return (uint8_t)gather8(*spr_half(a) >> spr_plane(a));
}

/* The fix tiles: byte i as the S ROM has it (a tile's column pairs at 0x10 +
 * y, 0x18 + y, y, 0x08 + y), kept where ng_s_pack() puts it */
static inline uint32_t fix_at(uint32_t i)
{
    i &= 0x1ffffu;
    return (i & ~31u) | (4u * (i & 7u) + (((i >> 3) & 3u) ^ 2u));
}

/* --- The DMA ------------------------------------------------------------------------- */

static struct
{
    uint32_t src, dst; /* REG_DMA_ADDR2, ADDR1 */
    uint32_t len;      /* words */
    uint16_t val;
    uint16_t config;
    uint8_t enabled;
} dma;

static int dma_len_limit; /* Geolith's option, off by default (see cd_dma_limit_len there) */

enum
{
    D_NONE,
    D_PRG,
    D_PAL,
    D_SPR,
    D_PCM,
    D_Z80,
    D_FIX
};

static int dma_dest(uint32_t a)
{
    a &= 0xffffff;
    if (a < 0x200000)
        return D_PRG;
    if (a >= 0x400000 && a < 0x800000)
        return D_PAL;
    if (a >= 0xe00000 && a < 0xf00000)
        switch (reg_transarea)
        {
        case AREA_SPR:
            return D_SPR;
        case AREA_PCM:
            return D_PCM;
        case AREA_Z80:
            return D_Z80;
        case AREA_FIX:
            return D_FIX;
        default:
            return D_NONE;
        }
    return D_NONE;
}

/* before the DMA writes where the picture or the Z80 reads */
static void dma_prepare(int d)
{
    if (d == D_SPR || d == D_FIX)
        ng_video_sync();
    else if (d == D_Z80 || d == D_PCM)
        ng_sound_sync_now();
}

static void dma_put(int d, uint32_t *ofs, uint16_t v)
{
    const uint32_t a = *ofs;
    switch (d)
    {
    case D_PRG:
        *ng_cd_prg(a) = v;
        break;
    case D_PAL:
        ng_palette_w(((ng.latch & NG_LATCH_PALBANK) ? 0x1000 : 0) + ((a >> 1) & 0xfff), v, 0xffff);
        break;
    case D_SPR:
        spr_w16(((uint32_t)spr_bank << 20) + (a & 0xffffeu), v);
        break;
    case D_PCM:
        ng.cd.mem.pcm[pcm_at(a)] = (uint8_t)v;
        break;
    case D_Z80:
        ng.cd.mem.z80[(a >> 1) & 0xffffu] = (uint8_t)v;
        break;
    case D_FIX:
        ng.cd.mem.fix[fix_at(a >> 1)] = (uint8_t)v;
        break;
    default:
        break;
    }
    *ofs = a + 2;
}

static uint16_t prg_r16(uint32_t a)
{
    return *ng_cd_prg(a);
}

#define BIOS_VAR_UPLOAD_LEN 0x10fefcu
#define DMA_CDBUF_MAX_WORDS 0x400u

static void dma_limit_len(uint32_t *len)
{
    if (!dma_len_limit || *len <= DMA_CDBUF_MAX_WORDS)
        return;
    const uint32_t biosval = ((uint32_t)prg_r16(BIOS_VAR_UPLOAD_LEN) << 16) | prg_r16(BIOS_VAR_UPLOAD_LEN + 2);
    if (biosval != *len * 2)
        return;
    *ng_cd_prg(BIOS_VAR_UPLOAD_LEN) = 0;
    *ng_cd_prg(BIOS_VAR_UPLOAD_LEN + 2) = (uint16_t)(DMA_CDBUF_MAX_WORDS * 2);
    *len = DMA_CDBUF_MAX_WORDS;
}

/* the LC8951's buffer to the destination: len words from DAC */
static void dma_from_buffer(int d, int split)
{
    if (lc.ifstat & LC_IFSTAT_DTBSY)
        return; /* DTRG not written */
    uint32_t dst = dma.dst, len = dma.len;
    dma_limit_len(&len);
    const uint32_t lc_words = (lc.dbc + 1u) / 2u;
    if (lc_words > 0 && len > lc_words)
        len = lc_words;
    const uint8_t *buf = ng.cd.mem.sectors;
    uint16_t dac = lc.dacl;
    for (uint32_t i = 0; i < len; i++)
    {
        const uint16_t w = (uint16_t)(buf[dac] << 8 | buf[(uint16_t)(dac + 1)]);
        if (split)
        {
            dma_put(d, &dst, w >> 8);
            dma_put(d, &dst, w);
        }
        else
            dma_put(d, &dst, w);
        dac = (uint16_t)(dac + 2);
    }
    lc_end_transfer();
}

/* The LC8953's microcode: the BIOS's configurations (the 16-bit mode word) */
static void dma_execute(void)
{
    if (!dma.enabled || dma.len == 0)
        return;
    int d = dma_dest(dma.dst);
    if (d == D_NONE)
    {
        dma.enabled = 0;
        return;
    }
    switch (dma.config)
    {
    case 0xffc5:
    case 0xff89: /* the buffer to the destination */
        dma_prepare(d);
        dma_from_buffer(d, 0);
        break;
    case 0xfc2d: /* the buffer to the odd bytes: each word as two */
        dma_prepare(d);
        dma_from_buffer(d, 1);
        break;
    case 0xfe3d:
    case 0xfe6d:
    case 0xe2dd:
    case 0xf2dd:
    {
        /* RAM to RAM, ADDR1 the source; e2dd/f2dd each word as its bytes
         * swapped, then itself (the sprites' uploads) */
        uint32_t src = dma.dst, dst = dma.src;
        d = dma_dest(dst);
        if (d == D_NONE)
            break;
        const int swap = dma.config == 0xe2dd || dma.config == 0xf2dd;
        if (!swap && (dst & 0xffffff) < 0x80)
        {
            /* Geolith: a blank vector table not written (Double Dragon
             * clears it before loading the real one) */
            int blank = 1;
            for (uint32_t i = 0; i < dma.len && blank; i++)
                if (prg_r16(src + i * 2))
                    blank = 0;
            if (blank)
                break;
        }
        dma_prepare(d);
        for (uint32_t i = 0; i < dma.len; i++)
        {
            const uint16_t w = prg_r16(src);
            if (swap)
                dma_put(d, &dst, (uint16_t)(w >> 8 | w << 8));
            dma_put(d, &dst, w);
            src += 2;
        }
        break;
    }
    case 0xfef5: /* the addresses themselves, two words each */
    {
        uint32_t addr = dma.dst, dst = dma.dst;
        dma_prepare(d);
        for (uint32_t i = 0; i < dma.len; i++)
        {
            dma_put(d, &dst, (uint16_t)(addr >> 16));
            dma_put(d, &dst, (uint16_t)addr);
            addr += 4;
        }
        break;
    }
    case 0xffcd:
    case 0xffdd: /* the fill value */
    {
        uint32_t dst = dma.dst;
        dma_prepare(d);
        if (d == D_PCM || d == D_Z80)
        {
            /* bytes one after the other, wrapping in the bank or the Z80's
             * RAM, as dma_put() writes them: set at once (the BIOS fills
             * both 512 KB banks of samples before each load, a frame of
             * 180 ms on the board one byte at a time) */
            const uint32_t size = d == D_PCM ? 0x80000u : 0x10000u;
            uint32_t at = (dst >> 1) & (size - 1), left = dma.len;
            while (left)
            {
                const uint32_t n = size - at < left ? size - at : left;
                if (d == D_PCM)
                    pcm_fill(((uint32_t)pcm_bank << 19) + at, n, (uint8_t)dma.val); /* (pcm_due) */
                else
                    memset(ng.cd.mem.z80 + at, (uint8_t)dma.val, n);
                left -= n;
                at = 0;
            }
            break;
        }
        for (uint32_t i = 0; i < dma.len; i++)
            dma_put(d, &dst, dma.val);
        break;
    }
    case 0xcffd: /* the addresses' bytes into odd bytes, four words each */
    {
        uint32_t addr = dma.dst, dst = dma.dst;
        dma_prepare(d);
        for (uint32_t i = 0; i < dma.len; i++)
        {
            dma_put(d, &dst, (uint16_t)(addr >> 24));
            dma_put(d, &dst, (uint16_t)(addr >> 16));
            dma_put(d, &dst, (uint16_t)(addr >> 8));
            dma_put(d, &dst, (uint16_t)addr);
            addr += 8;
        }
        break;
    }
    default:
        break;
    }
    dma.enabled = 0;
}

/* --- The drive's communication --------------------------------------------------- */

#define CD_STATUS_IDLE 0x00
#define CD_STATUS_PLAY 0x10
#define CD_STATUS_SEEK 0x20
#define CD_STATUS_SCAN 0x30
#define CD_STATUS_PAUSE 0x40
#define CD_STATUS_STOP 0x90
#define CD_STATUS_END 0xc0

static struct
{
    uint8_t cmd[5], status[5];
    uint8_t cmd_nybble, stat_nybble, strobe;
    uint8_t drive_status;
    uint32_t play_lba;
    uint8_t playing_audio, playing_data;
} cd;

static uint8_t cdda_playing;
static uint8_t irq_status;     /* FF000F's bits: 0x20 decoder, 0x10 communication */
static uint8_t cd_irq_enabled; /* FF0181 */
static uint16_t irq_mask1;     /* FF0002 */
static uint16_t irq_mask2;     /* FF0004 */
static uint64_t cd_last;       /* the sector timer's last tick */

/* --- The CD audio ---------------------------------------------------------------------
 * As the drive plays it: at each tick of the sector timer on an audio track
 * the sector there is read, and its 588 samples play over the tick's 160000
 * cycles (44.1 kHz on the 68000's 12 MHz clock: 147 samples every 40000
 * cycles). The samples due go into the frame's buffer as time passes - at
 * the ticks, the drive's commands, the frame's end - and the front end mixes
 * the last frame's (Geolith's mixer pulls the samples at its output's rate,
 * a stream apart from the drive). */
#define AUD_SECTOR 588
#define AUD_FRAME_MAX NG_CD_AUDIO_FRAME_MAX

static struct
{
    int16_t *sector;   /* the sector playing, stereo */
    int16_t *frame[2]; /* a frame's samples, stereo: one filled, one the last */
    uint8_t valid;     /* sector holds the samples of the sector playing */
    uint8_t w;         /* the frame buffer being filled */
    uint8_t sound, ready_sound;
    uint16_t n, ready_n;
    uint64_t total; /* the samples due so far */
    uint64_t start; /* the sector's first sample */
} aud;

static inline uint64_t aud_due(uint64_t t)
{
    return t * 147u / 40000u;
}

/* the samples due up to t, into the frame's buffer */
static void aud_advance(uint64_t t)
{
    const uint64_t due = aud_due(t);
    if (due <= aud.total)
        return;
    int16_t *out = aud.frame[aud.w];
    const int on = cdda_playing && aud.valid;
    for (uint64_t k = aud.total; k < due && aud.n < AUD_FRAME_MAX; k++)
    {
        int16_t l = 0, r = 0;
        if (on && k >= aud.start && k - aud.start < AUD_SECTOR)
        {
            const uint32_t i = (uint32_t)(k - aud.start) * 2u;
            l = aud.sector[i];
            r = aud.sector[i + 1];
            aud.sound = 1;
        }
        out[2 * aud.n] = l;
        out[2 * aud.n + 1] = r;
        aud.n++;
    }
    aud.total = due;
}

/* the sector the drive is on at t (a tick) */
static void aud_read(uint32_t lba, uint64_t t)
{
    const ng_cd_disc_t *d = ng.cd.mem.disc;
    aud.valid = d && d->read_audio(lba, aud.sector);
    aud.start = aud_due(t);
}

static void aud_reset(void)
{
    aud.sector = ng.cd.mem.audio;
    aud.frame[0] = aud.sector + 2 * AUD_SECTOR;
    aud.frame[1] = aud.frame[0] + 2 * AUD_FRAME_MAX;
    aud.valid = aud.sound = aud.ready_sound = 0;
    aud.n = aud.ready_n = 0;
    aud.total = aud_due(ng.tcur);
}

void ng_cd_frame_end(uint64_t t)
{
    if (pcm_due)
        pcm_settle((unsigned)__builtin_ctzll(pcm_due));
    aud_advance(t);
    aud.ready_n = aud.n;
    aud.ready_sound = aud.sound;
    aud.w ^= 1u;
    aud.n = 0;
    aud.sound = 0;
}

int ng_cd_audio(const int16_t **samples)
{
    if (!ng.rom.cd || !aud.ready_sound)
        return 0;
    *samples = aud.frame[aud.w ^ 1u];
    return aud.ready_n;
}

static inline int16_t clip16(int32_t v)
{
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

void ng_cd_audio_mix(int16_t *out, int n)
{
    const int16_t *in = NULL;
    const int m = ng_cd_audio(&in);
    ng_cd_mix(in, m, out, n);
}

void NG_HOT(ng_cd_mix)(const int16_t *in, int m, int16_t *out, int n)
{
    /* up to AUD_CARRY samples a frame ahead of the output, kept for the
     * next: an output at 44.1 kHz in step with the machine (the host's)
     * takes them unchanged, 745 or 746 a frame in a rhythm of its own */
    enum
    {
        AUD_CARRY = 4
    };
    static int16_t carry[2 * AUD_CARRY];
    static int ncarry;
    if (m <= 0 || n <= 0)
    {
        ncarry = 0;
        return;
    }
    const int have = m + ncarry;
    if (have >= n - AUD_CARRY && have <= n + AUD_CARRY)
    {
        int16_t l = 0, r = 0;
        for (int i = 0; i < n; i++)
        {
            if (i < have)
            {
                const int16_t *src = i < ncarry ? &carry[2 * i] : &in[2 * (i - ncarry)];
                l = src[0];
                r = src[1];
            }
            out[2 * i] = clip16(out[2 * i] + l);
            out[2 * i + 1] = clip16(out[2 * i + 1] + r);
        }
        int left = have - n;
        if (left < 0)
            left = 0;
        for (int i = 0; i < left; i++)
        {
            carry[2 * i] = in[2 * (m - left + i)];
            carry[2 * i + 1] = in[2 * (m - left + i) + 1];
        }
        ncarry = left;
        return;
    }
    /* stretched: linear between the frame's samples (the board's 735 a frame
     * at 60 Hz) */
    ncarry = 0;
    const uint32_t step = (uint32_t)(((uint64_t)(m - 1) << 16) / (uint32_t)(n > 1 ? n - 1 : 1));
    uint32_t pos = 0;
    for (int i = 0; i < n; i++, pos += step)
    {
        const int k = (int)(pos >> 16);
        const int k1 = k + 1 < m ? k + 1 : k;
        const int32_t f = (int32_t)(pos & 0xffffu);
        for (int c = 0; c < 2; c++)
        {
            const int32_t a = in[2 * k + c], b = in[2 * k1 + c];
            out[2 * i + c] = clip16(out[2 * i + c] + a + (((b - a) * f) >> 16));
        }
    }
}

/* the disc */
static unsigned d_tracks(void)
{
    return ng.cd.mem.disc ? ng.cd.mem.disc->tracks() : 0;
}

static uint32_t d_track_start(unsigned t)
{
    return ng.cd.mem.disc && t >= 1 && t <= d_tracks() ? ng.cd.mem.disc->track_start(t) : 0;
}

static int d_is_audio(unsigned t)
{
    return ng.cd.mem.disc && t >= 1 && t <= d_tracks() ? ng.cd.mem.disc->track_is_audio(t) : 0;
}

static uint32_t d_leadout(void)
{
    return ng.cd.mem.disc ? ng.cd.mem.disc->leadout() : 0;
}

static unsigned find_track(uint32_t lba)
{
    for (unsigned t = d_tracks(); t > 0; t--)
        if (lba >= d_track_start(t))
            return t;
    return 1;
}

static uint8_t comm_checksum(const uint8_t *pkt)
{
    unsigned sum = 0;
    for (int i = 0; i < 4; i++)
        sum += (pkt[i] >> 4) + (pkt[i] & 0x0fu);
    sum += (pkt[4] >> 4) + 5u;
    return (uint8_t)(~sum & 0x0fu);
}

static void comm_build_response(void)
{
    cd.status[4] = (uint8_t)((cd.status[4] & 0xf0) | comm_checksum(cd.status));
}

static void comm_reset(void)
{
    memset(&cd, 0, sizeof(cd));
    cd.drive_status = CD_STATUS_IDLE;
    cd.stat_nybble = 9;
    cd.strobe = 1;
    cd.status[0] = cd.drive_status;
    comm_build_response();
}

static void status_set(uint8_t s0, uint8_t s1, uint8_t s2, uint8_t s3, uint8_t s4)
{
    cd.status[0] = s0;
    cd.status[1] = s1;
    cd.status[2] = s2;
    cd.status[3] = s3;
    cd.status[4] = s4;
}

static void play_from(uint32_t lba)
{
    const unsigned track = find_track(lba);
    if (d_is_audio(track))
    {
        cd.playing_audio = 1;
        cd.playing_data = 0;
        cdda_playing = 1;
    }
    else
    {
        cd.playing_audio = 0;
        cd.playing_data = 1;
        cdda_playing = 0;
    }
    cd.drive_status = CD_STATUS_PLAY;
    status_set(cd.drive_status | 0x02, to_bcd(track), 0, 0, 0);
}

static void comm_process_command(void)
{
    aud_advance(ng_now());
    if ((cd.cmd[4] & 0x0f) != comm_checksum(cd.cmd))
    {
        status_set(cd.drive_status, 0, 0, 0, 0);
        comm_build_response();
        return;
    }
    uint8_t m, s, f;
    switch (cd.cmd[0])
    {
    case 0x00: /* status */
        cd.status[0] = (uint8_t)((cd.status[0] & 0x0f) | cd.drive_status);
        break;
    case 0x10: /* stop */
        cd.playing_audio = cd.playing_data = 0;
        cdda_playing = 0;
        cd.drive_status = CD_STATUS_IDLE;
        status_set(cd.drive_status, 0, 0, 0, 0);
        break;
    case 0x20: /* the TOC and the position */
    {
        if (cd.drive_status == CD_STATUS_IDLE && d_tracks() > 0)
            cd.drive_status = CD_STATUS_STOP;
        const unsigned trk = find_track(cd.play_lba);
        const uint8_t data_flag = d_is_audio(trk) ? 0x00 : 0x40;
        switch (cd.cmd[1] & 0x0f)
        {
        case 0x00: /* absolute position */
        case 0x01: /* relative position */
            lba_to_msf(cd.play_lba + 150, &m, &s, &f);
            status_set(cd.drive_status | (cd.cmd[1] & 0x0f), to_bcd(m), to_bcd(s), to_bcd(f), data_flag);
            break;
        case 0x02: /* the track */
        {
            uint8_t idx = to_bcd(1);
            if (!d_is_audio(trk))
            {
                /* the index from the position, as the sub-Q channel gives
                 * it (in-game protection checks) */
                uint8_t pm, ps, pf;
                lba_to_msf(cd.play_lba, &pm, &ps, &pf);
                unsigned i = (pm * 60u + ps + 4u) / 4u;
                idx = to_bcd(i > 99 ? 99 : i);
            }
            status_set(cd.drive_status | 0x02, to_bcd(trk), idx, 0, data_flag);
            break;
        }
        case 0x03: /* the lead-out */
            lba_to_msf(d_leadout() + 150, &m, &s, &f);
            status_set(cd.drive_status | 0x03, to_bcd(m), to_bcd(s), to_bcd(f), 0);
            break;
        case 0x04: /* the first and the last track */
            status_set(cd.drive_status | 0x04, to_bcd(1), to_bcd(d_tracks()), 0, 0);
            break;
        case 0x05: /* track N's start */
        {
            const unsigned t = from_bcd(cd.cmd[2]);
            lba_to_msf(d_track_start(t) + 150, &m, &s, &f);
            status_set(cd.drive_status | 0x05, to_bcd(m), to_bcd(s),
                       (uint8_t)(to_bcd(f) | (d_is_audio(t) ? 0x00 : 0x80)), (uint8_t)(cd.cmd[2] << 4));
            break;
        }
        case 0x06: /* the end of the disc */
            if (cd.play_lba >= d_leadout())
                cd.drive_status = CD_STATUS_END;
            status_set(cd.drive_status | 0x06, 0, 0, 0, data_flag);
            break;
        case 0x07: /* the CDZ's disc recognition */
            status_set(cd.drive_status | 0x07, 0x02, 0, 0, 0);
            break;
        default:
            status_set(cd.drive_status, 0, 0, 0, 0);
            break;
        }
        break;
    }
    case 0x30: /* play from MSF */
    {
        uint32_t lba = (from_bcd(cd.cmd[1]) * 60u + from_bcd(cd.cmd[2])) * 75u + from_bcd(cd.cmd[3]);
        if (lba >= 150)
            lba -= 150;
        cd.play_lba = lba;
        play_from(lba);
        break;
    }
    case 0x40: /* seek */
    {
        uint32_t lba = (from_bcd(cd.cmd[1]) * 60u + from_bcd(cd.cmd[2])) * 75u + from_bcd(cd.cmd[3]);
        if (lba >= 150)
            lba -= 150;
        cd.play_lba = lba;
        cd.playing_audio = cd.playing_data = 0;
        cdda_playing = 0;
        cd.drive_status = CD_STATUS_PAUSE;
        status_set(CD_STATUS_SEEK, 0, 0, 0, 0);
        break;
    }
    case 0x50: /* the CDZ's, not known */
        cd.status[0] = cd.drive_status;
        break;
    case 0x60: /* pause */
        cdda_playing = 0;
        cd.drive_status = CD_STATUS_PAUSE;
        cd.status[0] = cd.drive_status;
        break;
    case 0x70: /* resume */
        if (cd.playing_audio || cd.playing_data)
        {
            cd.drive_status = CD_STATUS_PLAY;
            if (cd.playing_audio)
                cdda_playing = 1;
        }
        cd.status[0] = cd.drive_status;
        break;
    case 0x80: /* scan forward */
        cd.play_lba += 75;
        if (cd.play_lba >= d_leadout())
        {
            cd.play_lba = d_leadout() ? d_leadout() - 1 : 0;
            cd.drive_status = CD_STATUS_END;
        }
        else
            cd.drive_status = CD_STATUS_PLAY;
        cd.status[0] = CD_STATUS_SCAN;
        break;
    case 0x90: /* scan backward */
        cd.play_lba = cd.play_lba >= 75 ? cd.play_lba - 75 : 0;
        cd.drive_status = CD_STATUS_PLAY;
        cd.status[0] = CD_STATUS_SCAN;
        break;
    case 0xb0: /* to a track */
    {
        const unsigned t = from_bcd(cd.cmd[1]);
        if (t >= 1 && t <= d_tracks())
            cd.play_lba = d_track_start(t);
        play_from(cd.play_lba);
        cd.status[1] = to_bcd(t);
        break;
    }
    default: /* the protection's (0x02, 0x13, ... 0xe2) and the others */
        status_set(cd.drive_status, 0, 0, 0, 0);
        break;
    }
    comm_build_response();
}

/* --- The sector timer --------------------------------------------------------------- */

/* 68000 cycles a tick (Geolith's in 24 MHz master clocks: 375000 idle, 320000
 * at 1x, 160000 at 2x - the CDZ's and the UniBIOS's data) */
static uint8_t load_speed = 1; /* ng_cd_set_load_speed() */

static uint32_t tick_period(void)
{
    /* the CDZ's and the UniBIOS's data at 2x, faster if set; the front and
     * top loaders' BIOS (1x) fall behind at 2x already */
    if (cd.drive_status == CD_STATUS_PLAY && cd.playing_data)
        return (ng.cd.kind == NG_CD_BIOS_CDZ || ng.cd.kind == NG_CD_BIOS_UNI) ? 80000u / load_speed : 160000u;
    if (cd.drive_status == CD_STATUS_PLAY && cd.playing_audio)
        return 160000u;
    return 187500u;
}

void ng_cd_set_load_speed(unsigned times)
{
    load_speed = (uint8_t)(times < 1 ? 1 : times > 64 ? 64 : times);
}

/* the next tick from the last, as the drive's state now has it (Geolith
 * compares its counter with the new period at once) */
static void reschedule(void)
{
    ng.cd.next = cd_last + tick_period();
    if (ng.in_cpu)
        m68k_end_timeslice();
}

static void update_cd_irq(void)
{
    ng_update_irq();
}

void ng_cd_tick(void)
{
    cd_last = ng.cd.next;
    aud_advance(cd_last);
    aud.valid = 0;
    if (cd.drive_status == CD_STATUS_PLAY && (cd.playing_data || cd.playing_audio))
    {
        const int audio = d_is_audio(find_track(cd.play_lba));
        cd.playing_audio = (uint8_t)audio;
        cd.playing_data = (uint8_t)!audio;
        cdda_playing = (uint8_t)audio;
        if (audio)
            aud_read(cd.play_lba, cd_last);
        if (cd.playing_data)
            lc_sector_decoded(cd.play_lba);
        if (lc.decoder_enabled && (irq_mask1 & 0x500) == 0x500 && (lc.ifctrl & LC_IFCTRL_DECIEN) &&
            !(lc.ifstat & LC_IFSTAT_DECI))
        {
            irq_status |= 0x20;
            ng.cd.irq |= NG_CD_IRQ_DECODER;
        }
        cd.play_lba++;
    }
    if ((irq_mask1 & 0x50) == 0x50 && cd_irq_enabled)
    {
        irq_status |= 0x10;
        ng.cd.irq |= NG_CD_IRQ_COMMUNICATION;
    }
    update_cd_irq();
    ng.cd.next = cd_last + tick_period();
}

int ng_cd_irq_ack(void)
{
    int vector;
    if (ng.cd.irq & NG_CD_IRQ_DECODER)
    {
        ng.cd.irq &= (uint8_t)~NG_CD_IRQ_DECODER;
        vector = 0x54 / 4;
    }
    else
    {
        ng.cd.irq &= (uint8_t)~NG_CD_IRQ_COMMUNICATION;
        vector = 0x58 / 4;
    }
    update_cd_irq();
    return vector;
}

/* --- The registers (0xff0000-0xff01ff) ----------------------------------------------- */

static uint8_t reg_r8(unsigned a)
{
    switch (a & 0x1ff)
    {
    case 0x000f:
        return irq_status;
    case 0x0061:
        return dma.enabled ? 0x40 : 0x00;
    case 0x0103:
        return lc_reg_read();
    case 0x0161:
    {
        const uint8_t b = cd.status[cd.stat_nybble >> 1];
        return (uint8_t)(((cd.stat_nybble & 1) ? b & 0x0f : b >> 4) | cd.strobe << 4);
    }
    default:
        return 0;
    }
}

static uint16_t reg_r16(unsigned a)
{
    a &= 0x1ff;
    switch (a)
    {
    case 0x0004:
        return irq_mask2;
    case 0x011c:
    {
        /* 11CLNNNN 00000000: C the mechanism (0 top loader, CDZ), L the lid,
         * N the nationality */
        const unsigned nat = ng.cd.mem.region == NG_CD_REGION_JP   ? 0x0f00
                             : ng.cd.mem.region == NG_CD_REGION_US ? 0x0e00
                                                                   : 0x0d00;
        const unsigned tray = (ng.cd.kind == NG_CD_BIOS_FRONT || ng.cd.kind == NG_CD_BIOS_TOP) ? 0x1000 : 0;
        return (uint16_t)(0xc000 | nat | tray);
    }
    case 0x0188:
    case 0x018a:
    {
        /* the sample playing, bit-reversed (the BIOS's CD player meters) */
        ng_m68k_changes++;
        const uint64_t k = aud_due(ng_now());
        if (!cdda_playing || !aud.valid || k < aud.start || k - aud.start >= AUD_SECTOR)
            return 0;
        uint16_t v = (uint16_t)aud.sector[(uint32_t)(k - aud.start) * 2u + (a == 0x018a)];
        v = (uint16_t)((v & 0x5555u) << 1 | (v >> 1 & 0x5555u));
        v = (uint16_t)((v & 0x3333u) << 2 | (v >> 2 & 0x3333u));
        v = (uint16_t)((v & 0x0f0fu) << 4 | (v >> 4 & 0x0f0fu));
        return (uint16_t)(v << 8 | v >> 8);
    }
    default:
        return (uint16_t)(reg_r8(a) << 8 | reg_r8(a + 1));
    }
}

static void reg_w8(unsigned a, uint8_t v)
{
    switch (a & 0x1ff)
    {
    case 0x000f: /* the CD interrupts acknowledged */
        if (v & 0x20)
        {
            irq_status &= (uint8_t)~0x20;
            ng.cd.irq &= (uint8_t)~NG_CD_IRQ_DECODER;
        }
        if (v & 0x10)
        {
            irq_status &= (uint8_t)~0x10;
            ng.cd.irq &= (uint8_t)~NG_CD_IRQ_COMMUNICATION;
        }
        update_cd_irq();
        break;
    case 0x0061:
        if (v == 0x40)
        {
            dma.enabled = 1;
            dma_execute();
        }
        else if (v == 0x00)
            memset(&dma, 0, sizeof(dma));
        break;
    case 0x0101:
        lc.regptr = v & 0x0f;
        break;
    case 0x0103:
        lc_reg_write(v);
        break;
    case 0x0105:
        reg_transarea = v & 0x07;
        break;
    case 0x0111:
    case 0x0115:
    case 0x0119:
    {
        const uint8_t bit = (a & 0x1ff) == 0x0111 ? NG_CDV_SPR : (a & 0x1ff) == 0x0115 ? NG_CDV_FIX : NG_CDV_VIDEO;
        /* FF0111/0115: 1 hides the layer; FF0119: 1 shows the picture */
        const int on = bit == NG_CDV_VIDEO ? v != 0 : v == 0;
        const uint8_t n = on ? (uint8_t)(ng.cd.video | bit) : (uint8_t)(ng.cd.video & ~bit);
        if (n != ng.cd.video)
        {
            ng_video_sync();
            ng.cd.video = n;
        }
        break;
    }
    /* the DRAM's buses: mapped into the transfer area (0x0121-0x0129), given
     * back (0x0141-0x0149, 0x0131/0x0133) */
    case 0x0121:
        busreq_spr = 1;
        break;
    case 0x0123:
        busreq_pcm = 1;
        break;
    case 0x0127:
        ng_cd_z80_busreq(1);
        break;
    case 0x0129:
        busreq_fix = 1;
        break;
    case 0x0131:
    case 0x0141:
        busreq_spr = 0;
        break;
    case 0x0133:
    case 0x0143:
        busreq_pcm = 0;
        break;
    case 0x0147:
        ng_cd_z80_busreq(0);
        break;
    case 0x0149:
        busreq_fix = 0;
        break;
    case 0x0163: /* a command's nibble */
    {
        if (cd.cmd_nybble >= 10)
            cd.cmd_nybble = 0;
        uint8_t *b = &cd.cmd[cd.cmd_nybble / 2];
        if (cd.cmd_nybble & 1)
            *b = (uint8_t)((*b & 0xf0) | (v & 0x0f));
        else
            *b = (uint8_t)((*b & 0x0f) | (v & 0x0f) << 4);
        break;
    }
    case 0x0165: /* the nibble pointers */
        switch (v)
        {
        case 0x01:
            cd.cmd_nybble = (uint8_t)((cd.cmd_nybble + 1) % 10);
            if (cd.cmd_nybble == 0)
            {
                comm_process_command();
                reschedule();
            }
            break;
        case 0x02:
            cd.strobe = 0;
            cd.stat_nybble = (uint8_t)((cd.stat_nybble + 1) % 10);
            break;
        case 0x03:
            cd.strobe = 1;
            break;
        default:
            break;
        }
        break;
    case 0x016f: /* the watchdog: 0 on, 1 off */
        ng.cd.wd_on = v == 0;
        if (ng.cd.wd_on)
            ng.wd_kick = ng_now();
        break;
    case 0x0181: /* the CD interrupts enabled; the communication reset */
        cd_irq_enabled = v != 0;
        cd.cmd_nybble = 0;
        cd.stat_nybble = 9;
        cd.strobe = 1;
        break;
    case 0x0183: /* the Z80's reset (0: held) */
        ng_cd_z80_reset_line(v == 0);
        break;
    case 0x01a1:
        spr_bank = v & 3;
        break;
    case 0x01a3:
        pcm_bank = v & 1;
        break;
    default:
        break;
    }
}

static void reg_w16(unsigned a, uint16_t v)
{
    a &= 0x1ff;
    switch (a)
    {
    case 0x0000: /* the drive's reset */
        cd.playing_audio = cd.playing_data = 0;
        cdda_playing = 0;
        cd.drive_status = CD_STATUS_IDLE;
        reschedule();
        return;
    case 0x0002:
        irq_mask1 = v;
        return;
    case 0x0004:
        irq_mask2 = v;
        if (ng.cd.vbl_pending && (irq_mask2 & 0x30) == 0x30)
        {
            ng.cd.vbl_pending = 0;
            ng.irq1 = 1;
            ng_update_irq();
        }
        return;
    case 0x0006:
    case 0x0008:
    case 0x000a:
        return;
    case 0x0064:
        dma.dst = (dma.dst & 0xffff) | (uint32_t)v << 16;
        return;
    case 0x0066:
        dma.dst = (dma.dst & 0xffff0000u) | v;
        return;
    case 0x0068:
        dma.src = (dma.src & 0xffff) | (uint32_t)v << 16;
        return;
    case 0x006a:
        dma.src = (dma.src & 0xffff0000u) | v;
        return;
    case 0x006c:
        dma.val = v;
        return;
    case 0x0070:
        dma.len = (dma.len & 0xffff) | (uint32_t)v << 16;
        return;
    case 0x0072:
        dma.len = (dma.len & 0xffff0000u) | v;
        return;
    case 0x007e:
        dma.config = v;
        return;
    default:
        if (a >= 0x0080 && a <= 0x008e)
            return; /* the microcode's words */
        reg_w8(a, (uint8_t)(v >> 8));
        reg_w8(a + 1, (uint8_t)v);
        return;
    }
}

int ng_cd_vbl_masked(void)
{
    return (irq_mask2 & 0x30) != 0x30;
}

/* --- The transfer area (0xe00000-0xefffff) -------------------------------------------- */

static uint8_t transfer_r8(unsigned a)
{
    a &= 0xfffff;
    switch (reg_transarea)
    {
    case AREA_SPR:
        if (busreq_spr)
            return spr_r8(((uint32_t)spr_bank << 20) + a);
        break;
    case AREA_PCM:
        if (busreq_pcm && (a & 1))
            return ng.cd.mem.pcm[pcm_at(a)];
        break;
    case AREA_Z80:
        if (ng.cd.z80_busreq && (a & 1))
            return ng.cd.mem.z80[(a >> 1) & 0xffff];
        break;
    case AREA_FIX:
        if (busreq_fix && (a & 1))
            return ng.cd.mem.fix[fix_at(a >> 1)];
        break;
    default:
        break;
    }
    return 0xff;
}

static uint16_t transfer_r16(unsigned a)
{
    a &= 0xfffff;
    switch (reg_transarea)
    {
    case AREA_SPR:
        if (busreq_spr)
            return spr_r16(((uint32_t)spr_bank << 20) + (a & 0xffffe));
        break;
    case AREA_PCM:
        if (busreq_pcm)
            return 0xff00u | ng.cd.mem.pcm[pcm_at(a)];
        break;
    case AREA_Z80:
        if (ng.cd.z80_busreq)
            return 0xff00u | ng.cd.mem.z80[(a >> 1) & 0xffff];
        break;
    case AREA_FIX:
        if (busreq_fix)
            return 0xff00u | ng.cd.mem.fix[fix_at(a >> 1)];
        break;
    default:
        break;
    }
    return 0xffff;
}

static void transfer_w8(unsigned a, uint8_t v)
{
    a &= 0xfffff;
    switch (reg_transarea)
    {
    case AREA_SPR:
        if (busreq_spr)
        {
            ng_video_sync();
            spr_w8(((uint32_t)spr_bank << 20) + a, v);
        }
        break;
    case AREA_PCM:
        /* no sound sync: the Z80 does not read the samples, and the YM2610's
         * are read when the frame's sound is made, after the frame (the
         * UniBIOS CD copies its own, 117 KB a word at a time, before its
         * loading screens: a sync each was 19 ms frames on the board) */
        if (busreq_pcm && (a & 1))
            ng.cd.mem.pcm[pcm_at(a)] = v;
        break;
    case AREA_Z80:
        if (ng.cd.z80_busreq && (a & 1))
            ng.cd.mem.z80[(a >> 1) & 0xffff] = v;
        break;
    case AREA_FIX:
        if (busreq_fix && (a & 1))
        {
            ng_video_sync();
            ng.cd.mem.fix[fix_at(a >> 1)] = v;
        }
        break;
    default:
        break;
    }
}

static void transfer_w16(unsigned a, uint16_t v)
{
    a &= 0xfffff;
    switch (reg_transarea)
    {
    case AREA_SPR:
        if (busreq_spr)
        {
            ng_video_sync();
            spr_w16(((uint32_t)spr_bank << 20) + (a & 0xffffe), v);
        }
        break;
    case AREA_PCM:
        if (busreq_pcm) /* (no sound sync: transfer_w8()) */
            ng.cd.mem.pcm[pcm_at(a)] = (uint8_t)v;
        break;
    case AREA_Z80:
        if (ng.cd.z80_busreq)
            ng.cd.mem.z80[(a >> 1) & 0xffff] = (uint8_t)v;
        break;
    case AREA_FIX:
        if (busreq_fix)
        {
            ng_video_sync();
            ng.cd.mem.fix[fix_at(a >> 1)] = (uint8_t)v;
        }
        break;
    default:
        break;
    }
}

/* --- 0xd00000-0xffffff ------------------------------------------------------------------ */

/* what an unmapped read gives: the next word of the program (prefetch), as
 * ng.c's */
static unsigned unmapped(void)
{
    return ng_m68k_fetch16(m68k_get_reg(NULL, M68K_REG_PC));
}

unsigned ng_cd_read16(unsigned a)
{
    if (a >= 0xe00000 && a < 0xf00000)
        return transfer_r16(a);
    if (a >= 0xff0000)
        return reg_r16(a);
    return unmapped();
}

unsigned ng_cd_read8(unsigned a)
{
    if (a >= 0xe00000 && a < 0xf00000)
        return transfer_r8(a);
    if (a >= 0xff0000)
        return reg_r8(a); /* Geolith: the word registers (FF0004, FF011C, ...) as words only */
    const unsigned w = unmapped();
    return (a & 1) ? (w & 0xff) : (w >> 8);
}

void ng_cd_write16(unsigned a, unsigned v)
{
    if (a >= 0xe00000 && a < 0xf00000)
        transfer_w16(a, (uint16_t)v);
    else if (a >= 0xff0000)
        reg_w16(a, (uint16_t)v);
}

void ng_cd_write8(unsigned a, unsigned v)
{
    if (a >= 0xe00000 && a < 0xf00000)
        transfer_w8(a, (uint8_t)v);
    else if (a >= 0xff0000)
        reg_w8(a, (uint8_t)v);
}

/* --- Start --------------------------------------------------------------------------------- */

int ng_cd_bios_kind(const uint16_t *bios)
{
    if (!bios || bios[0] != 0x0010 || bios[1] != 0xf300)
        return NG_CD_BIOS_UNKNOWN;
    if (bios[0x150 / 2] == 0xa44b && bios[0x152 / 2] == 0x152f)
        return NG_CD_BIOS_UNI;
    if (bios[0x6c / 2] != 0x00c0)
        return NG_CD_BIOS_UNKNOWN;
    switch (bios[0x6e / 2])
    {
    case 0xa3e8:
        return NG_CD_BIOS_CDZ;
    case 0xc85e:
        return NG_CD_BIOS_FRONT;
    case 0xc222:
        return NG_CD_BIOS_TOP;
    default:
        return NG_CD_BIOS_UNKNOWN;
    }
}

void ng_cd_bram_new(uint8_t *bram, int bios_kind, int region)
{
    memset(bram, 0, NG_CD_BRAM_BYTES);
    if (bios_kind == NG_CD_BIOS_UNI)
    {
        bram[0] = 0x56; /* "V2", the CDZ's mode, the region */
        bram[1] = 0x32;
        bram[2] = 0x02;
        bram[3] = region == NG_CD_REGION_JP ? 0x00 : region == NG_CD_REGION_EU ? 0x20 : 0x10;
    }
}

void ng_cd_power_on(void)
{
    ng.cd.z80_busreq = 1; /* Geolith: the CD starts with the Z80's bus held */
    cd_last = 0;
    pcm_due = 0; /* (cd_clear() has set all of it) */
}

void ng_cd_reset(void)
{
    reg_transarea = 0;
    spr_bank = pcm_bank = 0;
    busreq_spr = busreq_pcm = busreq_fix = 0;
    ng.cd.video = NG_CDV_SPR | NG_CDV_FIX; /* FF0119 0: no picture */
    ng.cd.z80_enabled = 0;
    ng.cd.z80_held = 0;
    ng.cd.wd_on = 0;
    irq_status = 0;
    ng.cd.irq = 0;
    cd_irq_enabled = 0;
    irq_mask1 = irq_mask2 = 0;
    ng.cd.vbl_pending = 0;
    cdda_playing = 0;
    lc_reset();
    comm_reset();
    memset(&dma, 0, sizeof(dma));
    /* Geolith: with a disc in, the drive starts stopped (the CDZ's BIOS
     * waits for that); without one, idle */
    cd.drive_status = d_tracks() ? CD_STATUS_STOP : CD_STATUS_IDLE;
    cd.status[0] = cd.drive_status;
    comm_build_response();
    /* the sector timer counts on from the reset (Geolith clears its
     * counter) */
    cd_last = ng.tcur;
    ng.cd.next = cd_last + tick_period();
    aud_reset();
}
