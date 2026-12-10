/*
 * Fetching the sprites' rows a line draws from the graphics (flash, PSRAM)
 * into SRAM in the background (ng_video.c): on the board by the XIP's
 * streaming engine and the DMA, one chain of copies a line; on the host a
 * copy at a time, as the drawing asks for them, what is not copied yet
 * filled with a pattern (so that drawing a row before it is there shows on
 * the host too).
 *
 * A chain is n copies of a row (two words, ng_c_pack's packed row), from
 * srcs[0..n-1], to dst one after the other.
 *
 * On the board the XIP streams each copy (STREAM_ADDR, STREAM_CTR) into its
 * FIFO, in the QSPI bus's idle cycles, past the cache, and the copying
 * channel moves the words from the FIFO (read through XIP_AUX, paced by the
 * FIFO) into SRAM. Three control channels set up the next copy when one is
 * done: the stream's address, its count (which starts it), the copying
 * channel's count (which triggers it). The counts come from twos[], the
 * chain starting n entries before its 0: the size 0 halts the stream and is
 * a null trigger, which ends the chain. (The DMA's access to XIP_CTRL is
 * turned on for that: off by default.) Read straight through the XIP's bus
 * instead, each word would hold the DMA's read port for the QSPI read, and
 * the HSTX video's channel starves: the display loses the picture.
 *
 * The stream reads PSRAM as it is, so the cache's dirty lines are written
 * back when a game's graphics are in (ng_fetch_reset): they are not written
 * after that.
 *
 * From pico-cps1's cps_fetch.c.
 */
#include "ng_internal.h"

#if defined(PICO_ON_DEVICE) && PICO_ON_DEVICE
#include "hardware/dma.h"
#include "hardware/regs/addressmap.h"
#include "hardware/structs/accessctrl.h"
#include "hardware/structs/xip_ctrl.h"
#include "hardware/structs/xip_aux.h"
#include "hardware/xip_cache.h"

/* the copying channel, the stream's address, its count, the copy's count */
static int ch_copy = -1, ch_addr, ch_ctr, ch_trig;
static const uint32_t *chain_end; /* ch_trig's read address once the chain has ended */
/* the copies' sizes: 2, ..., 2, 0 (in SRAM: the DMA reads it) */
static uint32_t twos[NG_FETCH_MAX + 1];

/* a channel no one has: from the top, not claimed and never set up
 * (pico_shared's drivers take channels by number, or one found unclaimed
 * below 12, which they use without claiming it: the I2S audio's) */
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

/* a control channel: a word from its list (read address) to reg, then
 * chain_to */
static void control_channel(int ch, volatile void *reg, int chain_to)
{
    dma_channel_config k = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size(&k, DMA_SIZE_32);
    channel_config_set_read_increment(&k, true);
    channel_config_set_write_increment(&k, false);
    channel_config_set_chain_to(&k, (uint)chain_to);
    channel_config_set_irq_quiet(&k, true);
    dma_channel_configure((uint)ch, &k, reg, NULL, 1, false);
}

/* once, at the first game's start: after the board's drivers have set up
 * their channels */
int ng_fetch_init(void)
{
    if (ch_copy >= 0)
        return 1;
    const int c[4] = {free_channel(), free_channel(), free_channel(), free_channel()};
    if (c[0] < 0 || c[1] < 0 || c[2] < 0 || c[3] < 0)
    {
        for (int i = 0; i < 4; i++)
            if (c[i] >= 0)
                dma_channel_unclaim((uint)c[i]);
        return 0;
    }
    for (int i = 0; i < NG_FETCH_MAX; i++)
        twos[i] = 2;
    twos[NG_FETCH_MAX] = 0;
    /* the control channels write the stream's registers: the DMA may not
     * reach XIP_CTRL by default (ACCESSCTRL; its other masters as they were) */
    accessctrl_hw->xip_ctrl = ACCESSCTRL_PASSWORD_BITS | (accessctrl_hw->xip_ctrl & 0xffu) | ACCESSCTRL_XIP_CTRL_DMA_BITS;
    ch_copy = c[0];
    ch_addr = c[1];
    ch_ctr = c[2];
    ch_trig = c[3];
    dma_channel_config k = dma_channel_get_default_config((uint)ch_copy);
    channel_config_set_transfer_data_size(&k, DMA_SIZE_32);
    channel_config_set_read_increment(&k, false);
    channel_config_set_write_increment(&k, true);
    channel_config_set_dreq(&k, DREQ_XIP_STREAM);
    channel_config_set_chain_to(&k, (uint)ch_addr);
    channel_config_set_irq_quiet(&k, true);
    dma_channel_configure((uint)ch_copy, &k, NULL, (const void *)&xip_aux_hw->stream, 0, false);
    control_channel(ch_addr, &xip_ctrl_hw->stream_addr, ch_ctr);
    control_channel(ch_ctr, &xip_ctrl_hw->stream_ctr, ch_trig);
    control_channel(ch_trig, &dma_hw->ch[ch_copy].al1_transfer_count_trig, ch_trig); /* no chain: the copy is next */
    return 1;
}

void ng_fetch_reset(void)
{
    xip_cache_clean_all();
}

uint32_t NG_HOT(ng_fetch_src)(const uint8_t *p, uint32_t ofs)
{
    (void)ofs;
    /* the XIP address of the cached window (flash, PSRAM) */
    const uint32_t a = (uint32_t)p;
    if (a >= XIP_BASE && a < XIP_NOCACHE_NOALLOC_END)
        return (a & 0x03ffffffu) | XIP_BASE;
    return a;
}

void NG_HOT(ng_fetch_kick)(uint32_t *dst, const uint32_t *srcs, int n)
{
    const uint32_t *words = &twos[NG_FETCH_MAX - n];
    chain_end = &twos[NG_FETCH_MAX + 1];
    dma_hw->ch[ch_copy].write_addr = (uint32_t)dst;
    dma_hw->ch[ch_ctr].read_addr = (uint32_t)words;
    dma_hw->ch[ch_trig].read_addr = (uint32_t)words;
    dma_hw->ch[ch_addr].al3_read_addr_trig = (uint32_t)srcs;
}

int NG_HOT(ng_fetch_busy)(void)
{
    if (!chain_end)
        return 0;
    if ((dma_hw->ch[ch_copy].ctrl_trig | dma_hw->ch[ch_addr].ctrl_trig | dma_hw->ch[ch_ctr].ctrl_trig |
         dma_hw->ch[ch_trig].ctrl_trig) &
        DMA_CH0_CTRL_TRIG_BUSY_BITS)
        return 1;
    /* between two copies no channel may show busy for a moment: done is the
     * last control channel past the end */
    return dma_hw->ch[ch_trig].read_addr != (uint32_t)chain_end;
}

const uint32_t *NG_HOT(ng_fetch_landed)(void)
{
    return (const uint32_t *)dma_hw->ch[ch_copy].write_addr;
}

#else

static uint32_t *h_dst;
static const uint32_t *h_srcs;
static int h_left;
static uint32_t h_src_copy[NG_FETCH_MAX + 1]; /* the sources may share dst's words (ng_video.c) */

int ng_fetch_init(void)
{
    return 1;
}

void ng_fetch_reset(void)
{
}

/* the host's pointers do not fit the chain's 32-bit words: a source is
 * its offset in the graphics */
uint32_t ng_fetch_src(const uint8_t *p, uint32_t ofs)
{
    (void)p;
    return ofs;
}

void ng_fetch_kick(uint32_t *dst, const uint32_t *srcs, int n)
{
    memcpy(h_src_copy, srcs, sizeof(uint32_t) * (size_t)(n + 1));
    h_dst = dst;
    h_srcs = h_src_copy;
    h_left = n;
    for (int i = 0; i < 2 * n; i++)
        dst[i] = 0xa5a5a5a5u; /* not there yet: drawn, it shows */
}

/* one more copy */
static int h_step(void)
{
    if (!h_left)
        return 0;
    const uint32_t ofs = *h_srcs++;
    const uint8_t *p = ofs < ng.rom.c_split ? &ng.rom.c[ofs] : &ng.rom.c_hi[ofs - ng.rom.c_split];
    memcpy(h_dst, p, 8);
    h_dst += 2;
    h_left--;
    return 1;
}

int ng_fetch_busy(void)
{
    return h_step();
}

const uint32_t *ng_fetch_landed(void)
{
    h_step();
    return h_dst;
}

#endif
