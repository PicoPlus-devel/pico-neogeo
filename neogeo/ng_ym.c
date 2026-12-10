/*
 * The YM2610 as the Z80 sees it: the address latches, the SSG's registers
 * (it reads them back), the timers with their flags and IRQ, the busy flag
 * and the ADPCM channels' end flags. It makes no sound: every register
 * write is logged with the FM sample it comes before, and ng_synth plays the
 * log (on core1 on the board, a frame behind).
 *
 * The flags must be what the chip that makes the sound would show, so they
 * are ymfm's (ymfm_opn.cpp ym2610, ymfm_fm.ipp, ymfm_adpcm.cpp), step for
 * step: the timers' periods and reloads, the busy time of a write, and the
 * ADPCM-A and ADPCM-B channels' addresses, advanced as ymfm advances them
 * (A every third FM sample, B every FM sample by its delta-N) but without
 * decoding a sample.
 *
 * Times: Z80 cycles from power on. The FM samples: one every 72 Z80 cycles
 * (144 YM2610 clocks); S(t) = t / 72 samples are made by time t, and a
 * write at time t comes before sample S(t) + 1.
 */
#include "ng_internal.h"

#define BUSY_CYCLES 96u /* 32 x 6 YM2610 clocks */
#define EOS_FLAGS_MASK 0xbfu

static struct
{
    uint16_t addr;
    uint8_t ssg[16];
    uint8_t fm[0x30]; /* 0x00-0x2f: the timers' and the mode register */
    uint8_t a[0x30];  /* ADPCM-A */
    uint8_t b[0x10];  /* ADPCM-B */
    uint8_t status;   /* timer flags: A bit 0, B bit 1 */
    uint8_t eos, flag_mask;
    uint8_t irq;
    uint64_t busy_end;
    uint8_t running[2];
    uint64_t expiry[2];
    uint64_t adv_s; /* the ADPCM state is that after sample adv_s */
    struct
    {
        uint8_t playing, nib;
        uint32_t addr;
    } ca[6];
    struct
    {
        uint8_t playing, nib, live_eos;
        uint16_t position;
        uint32_t addr;
    } cb;
    /* the log */
    uint64_t frame_s; /* the samples made before the frame */
    uint32_t log[2][NG_YM_LOG_MAX];
    int n[2], cur;
    int closed_samples;
} ym;

static inline uint64_t samples_at(uint64_t t)
{
    return t / NG_FM_DIV;
}

static void NG_HOT(log_write)(uint64_t t, unsigned reg, unsigned data)
{
    const uint64_t s = samples_at(t);
    const uint32_t ofs = s > ym.frame_s ? (uint32_t)(s - ym.frame_s) : 0;
    if (ym.n[ym.cur] < NG_YM_LOG_MAX)
        ym.log[ym.cur][ym.n[ym.cur]++] = NG_YM_ENTRY(ofs, reg, data);
    ng.stats.ym_writes++;
}

/* --- Timers ------------------------------------------------------------------ */

static uint32_t period_units(int tnum)
{
    if (tnum == 0)
        return 1024u - (((uint32_t)ym.fm[0x24] << 2) | (ym.fm[0x25] & 3u));
    return 16u * (256u - ym.fm[0x26]);
}

static void update_timer(int tnum, int enable, int32_t delta, uint64_t t)
{
    if (enable && !ym.running[tnum])
    {
        const int32_t units = (int32_t)period_units(tnum) + delta;
        ym.expiry[tnum] = t + (uint64_t)(int64_t)units * NG_FM_DIV;
        ym.running[tnum] = 1;
    }
    else if (!enable)
        ym.running[tnum] = 0;
}

static void check_irq(void)
{
    ym.irq = (ym.status & 3) != 0;
}

static void mode_write(uint8_t data, uint64_t t)
{
    ym.fm[0x27] = data;
    uint8_t reset = 0;
    if (data & 0x20)
        reset |= 2;
    if (data & 0x10)
        reset |= 1;
    ym.status &= (uint8_t)~reset;
    update_timer(1, (data >> 1) & 1, -(int32_t)(samples_at(t) & 15), t);
    update_timer(0, data & 1, 0, t);
    check_irq();
}

int NG_HOT(ng_ym_advance)(uint64_t t)
{
    for (;;)
    {
        int tnum = -1;
        if (ym.running[0] && ym.expiry[0] <= t)
            tnum = 0;
        if (ym.running[1] && ym.expiry[1] <= t && (tnum < 0 || ym.expiry[1] < ym.expiry[0]))
            tnum = 1;
        if (tnum < 0)
            break;
        const uint64_t at = ym.expiry[tnum];
        if (tnum == 0 && (ym.fm[0x27] & 0x04))
            ym.status |= 1;
        else if (tnum == 1 && (ym.fm[0x27] & 0x08))
            ym.status |= 2;
        if (tnum == 0 && (ym.fm[0x27] >> 6) == 2)
            log_write(at, NG_YM_TIMER_A, 0);
        ym.running[tnum] = 0;
        update_timer(tnum, 1, 0, at);
        check_irq();
    }
    return ym.irq;
}

uint64_t ng_ym_next_event(void)
{
    uint64_t t = UINT64_MAX;
    if (ym.running[0])
        t = ym.expiry[0];
    if (ym.running[1] && ym.expiry[1] < t)
        t = ym.expiry[1];
    return t;
}

/* --- ADPCM ------------------------------------------------------------------- */

static void b_load_start(void)
{
    ym.cb.playing = 1;
    ym.cb.live_eos = 0;
    ym.cb.addr = ((uint32_t)ym.b[2] | ((uint32_t)ym.b[3] << 8)) << 8;
    ym.cb.nib = 0;
    ym.cb.position = 0;
}

static int any_playing(void)
{
    if (ym.cb.playing)
        return 1;
    for (int ch = 0; ch < 6; ch++)
        if (ym.ca[ch].playing)
            return 1;
    return 0;
}

/* the samples up to s, as ymfm's clock_fm_and_adpcm makes them */
static void NG_HOT(adpcm_advance)(uint64_t s)
{
    while (ym.adv_s < s)
    {
        if (!any_playing() && (((ym.cb.live_eos ? 0x40 : 0) ^ ym.eos) & 0x40) == 0)
        {
            ym.adv_s = s;
            return;
        }
        const uint64_t k = ++ym.adv_s;
        if (k % 3 == 0)
            for (int ch = 0; ch < 6; ch++)
            {
                if (!ym.ca[ch].playing)
                    continue;
                if (ym.ca[ch].nib == 0)
                {
                    const uint32_t end = (((uint32_t)ym.a[0x20 + ch] | ((uint32_t)ym.a[0x28 + ch] << 8)) + 1) << 8;
                    if (((ym.ca[ch].addr ^ end) & 0xfffff) == 0)
                    {
                        ym.ca[ch].playing = 0;
                        ym.eos |= (uint8_t)(1u << ch);
                        continue;
                    }
                    ym.ca[ch].addr++;
                    ym.ca[ch].nib = 1;
                }
                else
                    ym.ca[ch].nib = 0;
            }
        /* ADPCM-B: execute on, record off, playing */
        if (!(ym.b[0] & 0x80) || (ym.b[0] & 0x40))
            ym.cb.playing = 0;
        else if (ym.cb.playing)
        {
            const uint32_t pos = (uint32_t)ym.cb.position + ((uint32_t)ym.b[9] | ((uint32_t)ym.b[10] << 8));
            ym.cb.position = (uint16_t)pos;
            if (pos >= 0x10000)
            {
                ym.cb.nib ^= 1;
                if (ym.cb.nib == 0)
                {
                    const uint32_t end = ((((uint32_t)ym.b[4] | ((uint32_t)ym.b[5] << 8)) + 1) << 8) - 1;
                    const uint32_t limit = ((((uint32_t)ym.b[12] | ((uint32_t)ym.b[13] << 8)) + 1) << 8) - 1;
                    if (ym.cb.addr == end)
                    {
                        if (ym.b[0] & 0x10)
                            b_load_start();
                        else
                        {
                            ym.cb.playing = 0;
                            ym.cb.live_eos = 1;
                        }
                    }
                    else if (ym.cb.addr == limit)
                        ym.cb.addr = 0;
                    else
                        ym.cb.addr = (ym.cb.addr + 1) & 0xffffff;
                }
            }
        }
        const uint8_t live = ym.cb.live_eos ? 0x40 : 0;
        if ((live ^ ym.eos) & 0x40)
            ym.eos = (uint8_t)((ym.eos & ~0xc0) | live | (live << 1));
    }
}

static void a_write(unsigned reg, uint8_t data)
{
    ym.a[reg] = data;
    if (reg == 0)
        for (int ch = 0; ch < 6; ch++)
            if (data & (1u << ch))
            {
                ym.ca[ch].playing = !(data & 0x80);
                if (ym.ca[ch].playing)
                {
                    ym.ca[ch].addr = ((uint32_t)ym.a[0x10 + ch] | ((uint32_t)ym.a[0x18 + ch] << 8)) << 8;
                    ym.ca[ch].nib = 0;
                }
            }
}

static void b_write(unsigned reg, uint8_t data)
{
    if (reg == 0)
        data = (uint8_t)((data | 0x20) & ~0x40); /* the YM2610: external, no recording */
    ym.b[reg] = data;
    if (reg == 0)
    {
        if (data & 0x80)
            b_load_start();
        else
            ym.cb.live_eos = 0;
        if (data & 0x01)
        {
            ym.cb.playing = 0;
            ym.cb.live_eos = 0;
            ym.cb.nib = 0;
            ym.cb.position = 0;
            ym.cb.addr = 0;
        }
    }
}

/* --- The ports ----------------------------------------------------------------- */

uint8_t NG_HOT(ng_ym_read)(unsigned port, uint64_t t, int *timed)
{
    switch (port & 3)
    {
    case 0:
        ng_ym_advance(t);
        if (t < ym.busy_end)
        {
            *timed = 1;
            return (uint8_t)((ym.status & 3) | 0x80);
        }
        return ym.status & 3;
    case 1:
        if (ym.addr < 0x0e)
            return ym.ssg[ym.addr];
        if (ym.addr < 0x10)
            return 0xff;
        return ym.addr == 0xff ? 1 : 0;
    case 2:
        adpcm_advance(samples_at(t));
        if (any_playing() || (((ym.cb.live_eos ? 0x40 : 0) ^ ym.eos) & 0x40))
            *timed = 1;
        return ym.eos & ym.flag_mask;
    default:
        return 0;
    }
}

void NG_HOT(ng_ym_write)(unsigned port, uint8_t data, uint64_t t)
{
    switch (port & 3)
    {
    case 0:
        ym.addr = data;
        return;
    case 2:
        ym.addr = 0x100 | data;
        return;
    case 1:
        if (ym.addr & 0x100)
            return;
        break;
    default:
        if (!(ym.addr & 0x100))
            return;
        break;
    }
    const unsigned reg = ym.addr;
    ng_ym_advance(t);
    log_write(t, reg, data);
    ym.busy_end = t + BUSY_CYCLES;
    if (reg < 0x0e)
        ym.ssg[reg] = data;
    else if (reg >= 0x10 && reg < 0x1c)
    {
        adpcm_advance(samples_at(t));
        b_write(reg & 0x0f, data);
    }
    else if (reg == 0x1c)
    {
        adpcm_advance(samples_at(t));
        ym.flag_mask = (uint8_t)(~data & EOS_FLAGS_MASK);
        ym.eos &= (uint8_t)~(data & EOS_FLAGS_MASK);
    }
    else if (reg >= 0x100 && reg < 0x130)
    {
        adpcm_advance(samples_at(t));
        a_write(reg & 0x3f, data);
    }
    else if (reg >= 0x24 && reg < 0x28)
    {
        if (reg == 0x27)
            mode_write(data, t);
        else
            ym.fm[reg] = data;
    }
}

/* --- Reset and the frame --------------------------------------------------------- */

void ng_ym_reset(uint64_t t)
{
    if (t == 0)
    {
        memset(&ym, 0, sizeof(ym));
        ym.flag_mask = EOS_FLAGS_MASK;
        ym.b[12] = ym.b[13] = 0xff;
        return;
    }
    /* ymfm's reset(): the registers and the channels; the clock counters
     * go on */
    adpcm_advance(samples_at(t));
    ng_ym_advance(t);
    log_write(t, NG_YM_RESET, 0);
    memset(ym.ssg, 0, sizeof(ym.ssg));
    memset(ym.fm, 0, sizeof(ym.fm));
    memset(ym.a, 0, sizeof(ym.a));
    memset(ym.b, 0, sizeof(ym.b));
    ym.b[12] = ym.b[13] = 0xff;
    memset(ym.ca, 0, sizeof(ym.ca));
    memset(&ym.cb, 0, sizeof(ym.cb));
    ym.status = 0;
    ym.running[0] = ym.running[1] = 0;
    ym.eos = 0;
    ym.flag_mask = EOS_FLAGS_MASK;
    ym.addr = 0;
    check_irq();
}

void ng_ym_frame_end(uint64_t z_end)
{
    const uint64_t s_end = samples_at(z_end);
    adpcm_advance(s_end);
    const int samples = (int)(s_end - ym.frame_s);
    const int from = ym.cur, to = ym.cur ^ 1;
    ym.n[to] = 0;
    /* writes past the frame's last sample (the Z80 ran over its end) go to
     * the next frame */
    int kept = 0;
    for (int i = 0; i < ym.n[from]; i++)
    {
        const uint32_t e = ym.log[from][i];
        if ((int)NG_YM_SAMPLE(e) >= samples)
            ym.log[to][ym.n[to]++] = NG_YM_ENTRY(NG_YM_SAMPLE(e) - (uint32_t)samples, NG_YM_REG(e), NG_YM_DATA(e));
        else
            ym.log[from][kept++] = e;
    }
    ym.n[from] = kept;
    if ((uint32_t)kept > ng.stats.ym_log_max)
        ng.stats.ym_log_max = (uint32_t)kept;
    ym.closed_samples = samples;
    ym.cur = to;
    ym.frame_s = s_end;
}

ng_ym_log_t ng_ym_take_log(void)
{
    ng_ym_log_t l;
    l.entry = ym.log[ym.cur ^ 1];
    l.n = ym.n[ym.cur ^ 1];
    l.samples = ym.closed_samples;
    return l;
}
