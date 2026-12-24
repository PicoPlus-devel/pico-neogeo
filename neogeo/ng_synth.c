/*
 * The YM2610's sound from the register log (ng_synth.h).
 *
 * The log's times are FM samples (8 MHz / 144); the output rate need not be
 * that. A write lands on the output sample its time falls in, counted from
 * power on so that no rounding adds up.
 *
 * The mix is MAME's (neogeo.cpp): the FM and ADPCM at 0.98 to their side,
 * the SSG to both, at the level ymfm gives it (see the gains below).
 */
#include "ng_synth.h"

#include "ng_fm.h"
#include "ng_port.h"

#define CLOCK 8000000u

/* Q12. FM and ADPCM: 0.98. SSG: ng_fm.c renders it at half ym_ssg.c's
 * level; the gain matches ymfm's ym2610 times MAME's 0.84 (host harness,
 * --synth ymfm --mask 2 against --mask 2). */
#define FM_GAIN 4014
#define SSG_GAIN 7111

static uint32_t NG_RAM_DATA out_rate;
static uint64_t NG_RAM_DATA fm_total, out_total;
static unsigned NG_RAM_DATA keep = NG_SYNTH_ALL;

void ng_synth_start(const uint8_t *va, uint32_t va_size, const uint8_t *vb, uint32_t vb_size, uint32_t rate)
{
    out_rate = rate;
    fm_total = out_total = 0;
    ng_fm_init(CLOCK, rate, va, va_size, vb, vb_size);
}

void ng_synth_mask(unsigned k)
{
    keep = k;
}

/* the output sample an FM sample falls in */
static inline uint64_t out_at(uint64_t fm_sample)
{
    return fm_sample * out_rate * 144u / CLOCK;
}

/* (in SRAM: core 1 runs it for every write, see ng_fm.c's ssg_buf) */
static void NG_HOT(apply)(uint32_t e)
{
    if (keep != NG_SYNTH_ALL && (e = ng_synth_filter(e, keep)) == NG_SYNTH_DROP)
        return;
    const unsigned reg = NG_YM_REG(e);
    if (reg == NG_YM_TIMER_A)
        ng_fm_timer_a();
    else if (reg == NG_YM_RESET)
        ng_fm_reset();
    else
        ng_fm_write(reg, (uint8_t)NG_YM_DATA(e));
}
/* The core1 work that cannot wait a frame's sound (the card's reader,
 * ng_synth_set_yield()) runs between pieces of NG_SYNTH_PIECE samples. */
#define NG_SYNTH_PIECE 64
static void (*synth_yield)(void);

void ng_synth_set_yield(void (*fn)(void))
{
    synth_yield = fn;
}

static void NG_HOT(render)(int16_t *out, int n)
{
    while (n > NG_SYNTH_PIECE)
    {
        ng_fm_render(out, NG_SYNTH_PIECE, FM_GAIN, SSG_GAIN);
        out += 2 * NG_SYNTH_PIECE;
        n -= NG_SYNTH_PIECE;
        if (synth_yield)
            synth_yield();
    }
    if (n > 0)
        ng_fm_render(out, n, FM_GAIN, SSG_GAIN);
}


int NG_HOT(ng_synth_frame)(const ng_ym_log_t *log, int16_t *out)
{
    int written = 0;
    for (int i = 0; i < log->n; i++)
    {
        const uint32_t e = log->entry[i];
        const uint64_t at = out_at(fm_total + NG_YM_SAMPLE(e));
        if (at > out_total)
        {
            int n = (int)(at - out_total);
            if (written + n > NG_SYNTH_FRAME_MAX)
                n = NG_SYNTH_FRAME_MAX - written;
            render(out + 2 * written, n);
            written += n;
            out_total = at;
        }
        apply(e);
    }
    fm_total += (uint64_t)log->samples;
    const uint64_t end = out_at(fm_total);
    if (end > out_total)
    {
        int n = (int)(end - out_total);
        if (written + n > NG_SYNTH_FRAME_MAX)
            n = NG_SYNTH_FRAME_MAX - written;
        render(out + 2 * written, n);
        written += n;
        out_total = end;
    }
    return written;
}

void NG_HOT(ng_synth_frame_n)(const ng_ym_log_t *log, int16_t *out, int n)
{
    const uint32_t samples = log->samples > 0 ? (uint32_t)log->samples : 1u;
    int written = 0;
    for (int i = 0; i < log->n; i++)
    {
        const uint32_t e = log->entry[i];
        int at = (int)(NG_YM_SAMPLE(e) * (uint32_t)n / samples);
        if (at > n)
            at = n;
        if (at > written)
        {
            render(out + 2 * written, at - written);
            written = at;
        }
        apply(e);
    }
    if (n > written)
        render(out + 2 * written, n - written);
}
