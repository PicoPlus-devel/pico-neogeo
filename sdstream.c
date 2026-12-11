/*
 * The samples' blocks (neogeo/ng_vcache.h) and the sprites' graphics pages
 * (neogeo/ng_cpager.h) read from the card while a game runs: the SD card's
 * SPI with DMA, a little at a time from core1's loop (sdstream_poll()), which
 * also makes the sound that asks for the samples. The graphics' pages are
 * core0's jobs (sdstream_c_post()), read when no sample block waits.
 *
 * A block is 8 sectors of the sample file, read with READ_MULTIPLE_BLOCK
 * (CMD18); the next block asked for that follows on the card is read on
 * without a new command. Each sector lands in SRAM (the DMA) and is copied
 * into the block's slot in PSRAM past the cache (the slot's cache lines are
 * dropped once the block is in). The files' places on the card come from
 * the file system when the game starts (their clusters, merged into runs).
 *
 * The card is FatFs's otherwise: core0 lets it go to the reader (sdstream_run())
 * only while the game runs; before FatFs is used again it takes it back,
 * which waits until the reader is between commands.
 */
#include "sdstream.h"

#include <stdio.h>
#include <string.h>

#include "ff.h"
#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/structs/spi.h"
#include "hardware/sync.h"
#include "hardware/xip_cache.h"
#include "pico/platform.h"
#include "pico/time.h"

#include "neogeo/ng_vcache.h"


#define SECTORS (NG_VBLK / 512)
#define MAX_RUNS 48
#define CJOBS 8 /* the graphics' jobs queued */
#define TOKEN_US 200000u
#define READY_US 500000u
#define BACKOFF_US 50000u
#define MAX_ERRORS 20

/* The files' places in units of NG_VBLK: the samples' blocks (A's, then
 * B's), then the graphics' from c_first on. */
typedef struct
{
    uint32_t block, n, sector; /* units block .. block + n - 1 from card sector `sector` */
} run_t;

typedef struct
{
    uint8_t *dst;
    uint32_t unit, sec0, nsec; /* the unit, its first sector read, how many */
    uint32_t tag;
    uint32_t ok;
#if NG_FRAME_STATS
    uint32_t t_post;
#endif
} cjob_t;

static struct
{
    spi_inst_t *spi;
    unsigned cs;
    int dma_rx, dma_tx;
    run_t run[MAX_RUNS];
    int runs;
    int ok;
    uint32_t c_unit0, c_first, c_units; /* the graphics' first unit, its byte in the graphics, how many */
    int blocks_addressed; /* SDHC/SDXC: sector numbers, else byte addresses */
} sd = {.dma_rx = -1, .dma_tx = -1};

enum
{
    IDLE,
    READY, /* the card selected, waiting until it is not busy */
    TOKEN, /* waiting for a sector's start */
    DATA,  /* the sector coming in (DMA) */
    BACKOFF
};

static struct
{
    volatile uint8_t want; /* core0: the reader may use the card */
    volatile uint8_t busy; /* core1: it is (between want and letting go) */
    uint8_t state, open;
    uint32_t next_sector; /* what the open read gives next */
    uint32_t block;
    uint8_t *dst;
    int sec, nsec;
    uint8_t cjob; /* reading a graphics job (cj[taken % CJOBS]), not a block */
    uint32_t t0;
    int errors;
#if NG_FRAME_STATS
    uint32_t t_start, t_cmd; /* the job's start, its command's (0: none sent for it) */
    uint32_t last_poll;
    uint32_t t_idle; /* when the reader last had nothing to read */
#endif
} rd;

static sdstream_stats_t st;
static cjob_t cj[CJOBS];
static volatile uint32_t cj_post, cj_done; /* core0's posted, core1's done */
static uint32_t cj_taken;                  /* core1: the jobs started */
static uint32_t cj_collected;              /* core0: the results taken */
static uint8_t landing[516] __attribute__((aligned(4)));
/* the byte the transmit DMA sends while a sector comes in: in SRAM (a DMA
 * read from flash waits for the QMI behind the other cores' accesses, and
 * the DMA's other channels, the display's, wait with it) */
static uint8_t ff __attribute__((aligned(4))) = 0xff;

static int read_ccs(void);

/* a channel no one has: from the top, not claimed and never set up (the
 * I2S audio uses one below 12 without claiming it; see neogeo/ng_fetch.c) */
static int free_channel(void)
{
    for (int ch = NUM_DMA_CHANNELS - 1; ch >= 0; ch--)
        if (!dma_channel_is_claimed((uint)ch) && dma_hw->ch[ch].al1_ctrl == 0)
        {
            dma_channel_claim((uint)ch);
            return ch;
        }
    return -1;
}

/* --- The files' places ------------------------------------------------------------ */

/* the runs of `blocks` blocks of the file from byte ofs (a multiple of
 * NG_VBLK), numbered from `first` */
static int map_file(const char *path, uint32_t ofs, uint32_t first, uint32_t blocks)
{
    FIL fil;
    if (f_open(&fil, path, FA_READ) != FR_OK)
        return 0;
    FATFS *fs = fil.obj.fs;
    const uint32_t csize = fs->csize, bytes = csize * 512;
    int ok = bytes >= NG_VBLK && ofs % NG_VBLK == 0 && (uint64_t)ofs + (uint64_t)blocks * NG_VBLK <= f_size(&fil);
    uint32_t cl_at = ~0u, cl_sector = 0; /* the cluster looked up last: its index in the file, its first sector */
    for (uint32_t b = 0; ok && b < blocks; b++)
    {
        const uint32_t at = ofs + b * NG_VBLK;
        if (at / bytes != cl_at)
        {
            /* the cluster of byte at + 1 (f_lseek() to a cluster's start
             * stops at the end of the one before) */
            if (f_lseek(&fil, (FSIZE_t)at + 1) != FR_OK || fil.clust < 2)
            {
                ok = 0;
                break;
            }
            cl_at = at / bytes;
            cl_sector = (uint32_t)(fs->database + (LBA_t)csize * (fil.clust - 2));
        }
        const uint32_t sector = cl_sector + (at % bytes) / 512;
        run_t *r = sd.runs ? &sd.run[sd.runs - 1] : NULL;
        if (r && r->block + r->n == first + b && r->sector + r->n * SECTORS == sector)
            r->n++;
        else if (sd.runs < MAX_RUNS)
            sd.run[sd.runs++] = (run_t){first + b, 1, sector};
        else
            ok = 0;
    }
    f_close(&fil);
    return ok;
}

int sdstream_open(void *spi, unsigned cs_pin, const char *path, uint32_t va_ofs, uint32_t va_size, uint32_t vb_ofs,
                  uint32_t vb_size, uint32_t c_ofs, uint32_t c_first, uint32_t c_size)
{
    sd.ok = 0;
    sd.runs = 0;
    memset(&rd, 0, sizeof(rd));
    memset(cj, 0, sizeof(cj));
    cj_post = cj_done = cj_taken = cj_collected = 0;
    sd.c_units = 0;
    if (!spi)
        return 0;
    sd.spi = (spi_inst_t *)spi;
    sd.cs = cs_pin;
    if (!map_file(path, va_ofs, 0, va_size / NG_VBLK) ||
        (vb_size && !map_file(path, vb_ofs, va_size / NG_VBLK, vb_size / NG_VBLK)))
        return 0;
    if (c_size > c_first)
    {
        if (c_first % NG_VBLK)
            return 0;
        sd.c_unit0 = (va_size + vb_size) / NG_VBLK;
        sd.c_first = c_first;
        sd.c_units = (c_size - c_first + NG_VBLK - 1) / NG_VBLK;
        if (!map_file(path, c_ofs + c_first, sd.c_unit0, sd.c_units))
            return 0;
    }
    if (!sd.runs)
        return 0;
    const int ccs = read_ccs();
    if (ccs < 0)
        return 0;
    sd.blocks_addressed = ccs;
    if (sd.dma_rx < 0)
        sd.dma_rx = free_channel();
    if (sd.dma_tx < 0)
        sd.dma_tx = free_channel();
    if (sd.dma_rx < 0 || sd.dma_tx < 0)
        return 0;
    printf("  card reads on DMA channels %d and %d\n", sd.dma_rx, sd.dma_tx);
    dma_channel_config c = dma_channel_get_default_config((uint)sd.dma_rx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_dreq(&c, spi_get_dreq(sd.spi, false));
    dma_channel_configure((uint)sd.dma_rx, &c, landing, &spi_get_hw(sd.spi)->dr, sizeof(landing) - 2, false);
    c = dma_channel_get_default_config((uint)sd.dma_tx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, spi_get_dreq(sd.spi, true));
    dma_channel_configure((uint)sd.dma_tx, &c, &spi_get_hw(sd.spi)->dr, &ff, sizeof(landing) - 2, false);
    memset(&st, 0, sizeof(st));
    st.runs = (uint32_t)sd.runs;
    st.ccs = (uint32_t)sd.blocks_addressed;
    st.first_sector = sd.run[0].sector;
    sd.ok = 1;
    return 1;
}

/* the card sector of block g, or ~0 */
static uint32_t sector_of(uint32_t g)
{
    for (int i = 0; i < sd.runs; i++)
        if (g - sd.run[i].block < sd.run[i].n)
            return sd.run[i].sector + (g - sd.run[i].block) * SECTORS;
    return ~0u;
}

/* --- SPI -------------------------------------------------------------------------- */

static uint8_t xchg(uint8_t v)
{
    spi_hw_t *hw = spi_get_hw(sd.spi);
    while (!(hw->sr & SPI_SSPSR_TNF_BITS))
        ;
    hw->dr = v;
    while (!(hw->sr & SPI_SSPSR_RNE_BITS))
        ;
    return (uint8_t)hw->dr;
}

static void cs(int level)
{
    while (spi_get_hw(sd.spi)->sr & SPI_SSPSR_BSY_BITS)
        ;
    gpio_put(sd.cs, level);
}

static uint8_t command(uint8_t cmd, uint32_t arg)
{
    xchg(0x40 | cmd);
    xchg((uint8_t)(arg >> 24));
    xchg((uint8_t)(arg >> 16));
    xchg((uint8_t)(arg >> 8));
    xchg((uint8_t)arg);
    xchg(0x01);
    if (cmd == 12)
        xchg(0xff); /* the stuff byte */
    uint8_t r;
    int n = 10;
    do
        r = xchg(0xff);
    while ((r & 0x80) && --n);
    return r;
}

/* the read running stopped and the card let go (it may stay busy a while:
 * the next command waits for it) */
static void close_read(void)
{
    if (rd.open)
        command(12, 0);
    rd.open = 0;
    cs(1);
    xchg(0xff);
}

/* the card's OCR (READ_OCR): whether it is addressed in sectors (CCS); -1:
 * it does not answer */
static int read_ccs(void)
{
    cs(0);
    xchg(0xff);
    const uint32_t t0 = time_us_32();
    while (xchg(0xff) != 0xff)
        if (time_us_32() - t0 > READY_US)
        {
            cs(1);
            xchg(0xff);
            return -1;
        }
    int ccs = -1;
    if (command(58, 0) == 0)
    {
        uint8_t ocr[4];
        for (int i = 0; i < 4; i++)
            ocr[i] = xchg(0xff);
        ccs = (ocr[0] & 0x40) != 0;
    }
    cs(1);
    xchg(0xff);
    return ccs;
}

/* the graphics' job read (or not): its result for core0 */
static void job_end(uint32_t ok)
{
#if NG_FRAME_STATS
    if (ok)
    {
        const uint32_t t = time_us_32() - rd.t_start;
        st.cjobs++;
        st.crun_us += t;
        if (t > st.crun_max)
            st.crun_max = t;
    }
#endif
    cj[cj_taken % CJOBS].ok = ok;
    cj_taken++;
    __dmb();
    cj_done = cj_taken;
    rd.cjob = 0;
}

static void fail_at(uint32_t byte)
{
    st.fail_state = rd.state;
    st.fail_byte = byte;
    st.fail_sector = rd.next_sector;
}

static void fail(void)
{
    if (dma_channel_is_busy((uint)sd.dma_rx) || dma_channel_is_busy((uint)sd.dma_tx))
    {
        dma_channel_abort((uint)sd.dma_rx);
        dma_channel_abort((uint)sd.dma_tx);
        while (spi_get_hw(sd.spi)->sr & SPI_SSPSR_RNE_BITS)
            (void)spi_get_hw(sd.spi)->dr;
    }
    close_read();
    if (rd.cjob)
        job_end(0);
    else
        ng_vcache_failed(rd.block);
    st.errors++;
    if (++rd.errors >= MAX_ERRORS)
        sd.ok = 0; /* the card does not answer: no more reads (misses play silent) */
    rd.state = BACKOFF;
    rd.t0 = time_us_32();
}

/* --- The reader ------------------------------------------------------------------- */

static void start_sector(void)
{
    dma_channel_set_write_addr((uint)sd.dma_rx, landing, false);
    dma_channel_set_trans_count((uint)sd.dma_rx, sizeof(landing) - 2, false);
    dma_channel_set_read_addr((uint)sd.dma_tx, &ff, false);
    dma_channel_set_trans_count((uint)sd.dma_tx, sizeof(landing) - 2, false);
    dma_start_channel_mask(1u << sd.dma_rx | 1u << sd.dma_tx);
}

/* a sector in: into its place in the slot, past the cache */
static void sector_done(void)
{
    uint32_t *d = (uint32_t *)((uintptr_t)rd.dst + (uint32_t)rd.sec * 512 - XIP_BASE + XIP_NOCACHE_NOALLOC_BASE);
    const uint32_t *s = (const uint32_t *)landing;
    for (int i = 0; i < 128; i += 4)
    {
        d[i] = s[i];
        d[i + 1] = s[i + 1];
        d[i + 2] = s[i + 2];
        d[i + 3] = s[i + 3];
    }
    st.sectors++;
}

/* The reader is core1's; core0 works it too while it waits for the
 * graphics' pages (sdstream_assist()), the graphics' reads only. One core at
 * a time: the lock is taken around poll_work(). */
static volatile uint32_t rd_lock;

static inline __attribute__((always_inline)) bool try_lock(void)
{
    return __atomic_exchange_n(&rd_lock, 1u, __ATOMIC_ACQUIRE) == 0;
}

static inline __attribute__((always_inline)) void unlock(void)
{
    __atomic_store_n(&rd_lock, 0u, __ATOMIC_RELEASE);
}

/* c_only: core0's, no sample block taken (the samples' cache is core1's) */
static void __attribute__((noinline)) poll_work(int c_only)
{
    if (!rd.want)
    {
        if (rd.busy)
        {
            if (rd.state == DATA || rd.state == TOKEN || rd.state == READY)
            {
                /* a block half read: given back, asked for again */
                while (dma_channel_is_busy((uint)sd.dma_rx))
                    ;
                close_read();
                if (rd.cjob)
                    job_end(0); /* asked for again */
                else
                    ng_vcache_failed(rd.block);
            }
            else if (rd.open)
                close_read();
            rd.state = IDLE;
            __dmb();
            rd.busy = 0;
        }
        return;
    }
    if (!sd.ok)
    {
        /* given up: the card let go */
        if (rd.busy)
        {
            if (rd.open)
                close_read();
            rd.state = IDLE;
            __dmb();
            rd.busy = 0;
        }
        return;
    }
    if (!rd.busy)
    {
        rd.busy = 1;
        __dmb();
    }
    const uint32_t t_in = time_us_32();
    for (int step = 0; step < 6; step++)
    {
        switch (rd.state)
        {
        case BACKOFF:
            if (time_us_32() - rd.t0 < BACKOFF_US)
                goto out;
            rd.state = IDLE;
            /* fall through */
        case IDLE:
        {
            /* a sample block first, else a graphics' job */
            const int32_t next = c_only ? -1 : ng_vcache_next();
            uint32_t sector = ~0u, g;
            uint8_t *dst;
            if (next >= 0 && ng_vcache_take(&g, &dst)) /* (no slot free for it: a graphics' job meanwhile) */
            {
                sector = sector_of((uint32_t)next);
                if (sector == ~0u)
                {
                    ng_vcache_failed(g);
                    st.errors++;
                    break;
                }
                rd.block = g;
                rd.dst = dst;
                rd.nsec = SECTORS;
                rd.cjob = 0;
            }
            else if (cj_taken != cj_post)
            {
                __dmb();
                const cjob_t *j = &cj[cj_taken % CJOBS];
                sector = sector_of(j->unit);
                if (sector == ~0u)
                {
                    rd.cjob = 1;
                    job_end(0);
                    st.errors++;
                    break;
                }
                sector += j->sec0;
                rd.dst = j->dst;
                rd.nsec = (int)j->nsec;
                rd.cjob = 1;
#if NG_FRAME_STATS
                rd.t_start = time_us_32();
                {
                    const uint32_t w = rd.t_start - j->t_post;
                    st.cwait_us += w;
                    if (w > st.cwait_max)
                        st.cwait_max = w;
                    /* idle since before the post: all of it core1's notice */
                    const uint32_t idle_for = rd.t_start - rd.t_idle;
                    const uint32_t notice = idle_for < w ? idle_for : w;
                    st.cnotice_us += notice;
                    st.cqueue_us += w - notice;
                    if (notice > st.cnotice_max)
                        st.cnotice_max = notice;
                }
                rd.t_cmd = 0;
#endif
            }
            else
            {
                if (rd.open)
                    close_read();
#if NG_FRAME_STATS
                rd.t_idle = time_us_32();
#endif
                goto out;
            }
            rd.sec = 0;
            rd.t0 = time_us_32();
            if (rd.open && sector == rd.next_sector)
            {
                rd.state = TOKEN;
                st.continued++;
                break;
            }
            if (rd.open)
                close_read();
            rd.next_sector = sector;
            cs(0);
            xchg(0xff);
            rd.state = READY;
            break;
        }
        case READY:
            if (xchg(0xff) != 0xff)
            {
                if (time_us_32() - rd.t0 > READY_US)
                {
                    fail_at(0x100);
                    fail();
                }
                goto out;
            }
            {
                const uint32_t r1 = command(18, sd.blocks_addressed ? rd.next_sector : rd.next_sector * 512);
                if (r1 != 0)
                {
                    fail_at(r1);
                    fail();
                    goto out;
                }
            }
            rd.open = 1;
            st.commands++;
            rd.state = TOKEN;
            rd.t0 = time_us_32();
#if NG_FRAME_STATS
            rd.t_cmd = rd.cjob ? rd.t0 | 1u : 0;
#endif
            break;
        case TOKEN:
        {
            int got = 0;
            for (int i = 0; i < 16 && !got; i++)
            {
                const uint8_t t = xchg(0xff);
                if (t == 0xfe)
                    got = 1;
                else if (t != 0xff)
                {
                    fail_at(t);
                    fail();
                    goto out;
                }
            }
            if (!got)
            {
                if (time_us_32() - rd.t0 > TOKEN_US)
                {
                    fail_at(0x200);
                    fail();
                }
                goto out;
            }
#if NG_FRAME_STATS
            if (rd.t_cmd)
            {
                const uint32_t a = time_us_32() - rd.t_cmd;
                st.cacc_n++;
                st.cacc_us += a;
                if (a > st.cacc_max)
                    st.cacc_max = a;
                rd.t_cmd = 0;
            }
#endif
            start_sector();
            rd.state = DATA;
            goto out; /* 512 bytes take ~215 us at 19 MHz */
        }
        case DATA:
            if (dma_channel_is_busy((uint)sd.dma_rx))
                goto out;
            sector_done();
            rd.next_sector++;
            if (rd.cjob && ++rd.sec == rd.nsec)
            {
                xip_cache_invalidate_range((uintptr_t)rd.dst - XIP_BASE, (uint32_t)rd.nsec * 512);
                st.cpages++;
                rd.errors = 0;
                rd.state = IDLE;
                job_end(1);
            }
            else if (rd.cjob)
            {
                rd.state = TOKEN;
                rd.t0 = time_us_32();
            }
            else if (++rd.sec == SECTORS)
            {
                xip_cache_invalidate_range((uintptr_t)rd.dst - XIP_BASE, NG_VBLK);
#if NG_FRAME_STATS
                if (st.nchk < SDSTREAM_CHECKS)
                {
                    /* what the block holds, read back through the cache */
                    const uint32_t *w = (const uint32_t *)rd.dst;
                    uint32_t sum = 0;
                    for (int i = 0; i < (int)(NG_VBLK / 4); i++)
                        sum = sum * 31u + w[i];
                    st.chk[st.nchk][0] = rd.block;
                    st.chk[st.nchk][1] = sum;
                    st.nchk++;
                }
#endif
                ng_vcache_filled(rd.block);
                st.blocks++;
                rd.errors = 0;
                rd.state = IDLE;
            }
            else
            {
                rd.state = TOKEN;
                rd.t0 = time_us_32();
            }
            break;
        }
    }
out:
    {
        const uint32_t t = time_us_32() - t_in;
        st.poll_us += t;
        if (t > st.poll_us_max)
            st.poll_us_max = t;
    }
}

/* core1's loop calls this all the time: what has nothing to do returns here
 * (in SRAM) */
void __not_in_flash_func(sdstream_poll)(void)
{
#if NG_FRAME_STATS
    {
        const uint32_t now = time_us_32();
        if (rd.want)
        {
            const uint32_t g = now - rd.last_poll;
            if (g > st.gap_max)
                st.gap_max = g;
        }
        rd.last_poll = now;
    }
#endif
    if (rd.want == rd.busy && (!rd.want || (rd.state == IDLE && !rd.open && !ng_vcache_waiting && cj_taken == cj_post)))
        return;
    if (!sd.ok && !rd.busy)
        return;
    if (rd.want && rd.state == DATA && dma_channel_is_busy((uint)sd.dma_rx))
        return;
    if (!try_lock())
        return; /* core0's (sdstream_assist()) */
    poll_work(0);
    unlock();
}

void __not_in_flash_func(sdstream_assist)(void)
{
    if (!rd.want || !rd.busy || !sd.ok)
        return; /* (the card handed over by core1 first) */
    if (rd.state == DATA && dma_channel_is_busy((uint)sd.dma_rx))
        return;
    if (!try_lock())
        return;
    /* a sample block being read is core1's to finish */
    if (rd.state == IDLE || rd.state == BACKOFF || rd.cjob)
        poll_work(1);
    unlock();
}

void sdstream_run(int on)
{
    if (on)
    {
        rd.want = (uint8_t)(sd.ok != 0);
        return;
    }
    rd.want = 0;
    __dmb();
    const uint32_t t0 = time_us_32();
    while (rd.busy && time_us_32() - t0 < 300000)
        tight_loop_contents();
    if (rd.busy && sd.spi)
    {
        /* core1 did not let go (it does not answer): the card let go here */
        if (sd.dma_rx >= 0)
            dma_channel_abort((uint)sd.dma_rx);
        if (sd.dma_tx >= 0)
            dma_channel_abort((uint)sd.dma_tx);
        while (spi_get_hw(sd.spi)->sr & SPI_SSPSR_RNE_BITS)
            (void)spi_get_hw(sd.spi)->dr;
        rd.open = 0;
        gpio_put(sd.cs, 1);
        rd.busy = 0;
        rd.state = IDLE;
    }
}

int sdstream_active(void)
{
    return sd.ok && rd.want;
}

int sdstream_c_post(uint32_t tag, uint8_t *dst, uint32_t ofs, uint32_t len)
{
    if (!sd.c_units || cj_post - cj_collected >= CJOBS || ofs < sd.c_first || len == 0 || len % 512 || ofs % 512)
        return 0;
    const uint32_t rel = ofs - sd.c_first, unit = rel / NG_VBLK, in = rel % NG_VBLK;
    if (unit >= sd.c_units || in + len > NG_VBLK)
        return 0; /* within one unit */
    cjob_t *j = &cj[cj_post % CJOBS];
    j->dst = dst;
    j->unit = sd.c_unit0 + unit;
    j->sec0 = in / 512;
    j->nsec = len / 512;
    j->tag = tag;
    j->ok = 0;
#if NG_FRAME_STATS
    j->t_post = time_us_32();
#endif
    __dmb();
    cj_post = cj_post + 1;
    return 1;
}

void sdstream_stats_reset_max(void)
{
    st.cwait_max = st.crun_max = st.cacc_max = st.gap_max = st.cnotice_max = 0;
}

int sdstream_c_done(uint32_t *tag, int *ok)
{
    if (cj_collected == cj_done)
        return 0;
    __dmb();
    const cjob_t *j = &cj[cj_collected % CJOBS];
    *tag = j->tag;
    *ok = (int)j->ok;
    cj_collected++;
    return 1;
}

uint32_t sdstream_c_pending(void)
{
    return cj_post - cj_collected;
}

const sdstream_stats_t *sdstream_stats(void)
{
    return &st;
}
