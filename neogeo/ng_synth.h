/*
 * The YM2610's sound from the register log of a frame (ng_ym_take_log):
 * ng_fm.c (MAME 0.229's fm.cpp), rendered at the output rate. On the board
 * it runs on core1, a frame behind the machine; the timers and flags that
 * the Z80 sees are ng_ym.c's, on core0.
 */
#ifndef NG_SYNTH_H
#define NG_SYNTH_H

#include <stdint.h>

#include "ng.h"

#ifdef __cplusplus
extern "C" {
#endif

/* power on: the samples of ADPCM-A and ADPCM-B (vb NULL: those of A), and
 * the output rate */
void ng_synth_start(const uint8_t *va, uint32_t va_size, const uint8_t *vb, uint32_t vb_size, uint32_t rate);

/* a frame: the stereo samples (left, right) of the log's time at the output
 * rate into out; returns how many (about rate / 59.19, at most
 * NG_SYNTH_FRAME_MAX) */
#define NG_SYNTH_FRAME_MAX 1024
int ng_synth_frame(const ng_ym_log_t *log, int16_t *out);

/* The same, rendered as exactly n stereo samples (n <= NG_SYNTH_FRAME_MAX)
 * whatever the frame's length: the board runs a frame per display frame
 * (59.94 Hz, the Neo-Geo's are 59.19 Hz) and its audio takes n = rate / 60
 * samples a frame. The writes land in proportion; the chip runs at the rate
 * given to ng_synth_start(), so the pitch stays and the game's tempo is the
 * display's. */
void ng_synth_frame_n(const ng_ym_log_t *log, int16_t *out, int n);

/* Called between pieces of a frame's sound (64 samples), 0: none. The
 * board's core1 looks at the card's reader there, so a page asked for while
 * core1 makes a frame's sound (about 3 ms) is read meanwhile. */
void ng_synth_set_yield(void (*fn)(void));

/* Which parts sound (all by default): for comparing the parts with another
 * synthesis (the host harness). The parts are muted in the register writes,
 * so the same mask works on any chip model. */
#define NG_SYNTH_FM 1u
#define NG_SYNTH_SSG 2u
#define NG_SYNTH_ADPCMA 4u
#define NG_SYNTH_ADPCMB 8u
#define NG_SYNTH_ALL 15u
void ng_synth_mask(unsigned keep);

/* a log entry as the mask lets it through; NG_SYNTH_DROP: not at all */
#define NG_SYNTH_DROP 0xffffffffu
static inline uint32_t ng_synth_filter(uint32_t e, unsigned keep)
{
    const unsigned reg = NG_YM_REG(e);
    if (!(keep & NG_SYNTH_FM) && (reg == 0x28 || reg == NG_YM_TIMER_A))
        return NG_SYNTH_DROP; /* no key-on */
    if (!(keep & NG_SYNTH_SSG) && reg >= 0x08 && reg <= 0x0a)
        return e & ~0xffu; /* volume 0 */
    if (!(keep & NG_SYNTH_ADPCMA) && reg == 0x100)
        return NG_SYNTH_DROP; /* no key-on */
    if (!(keep & NG_SYNTH_ADPCMB) && reg == 0x10)
        return NG_SYNTH_DROP; /* no start */
    return e;
}

#ifdef __cplusplus
}
#endif

#endif
