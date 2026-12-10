// license:GPL-2.0+
// copyright-holders:Jarek Burczynski,Tatsuyuki Satoh
/*
 * The YM2610's sound, rendered at any rate: MAME's fm.cpp and ymdeltat.cpp
 * as of MAME 0.229 (the last before ymfm), their YM2610 path only, in plain
 * C. The FM part grew out of pico-robocop2's YM2203 port (ym2203.c); the SSG
 * is ym_ssg.c (ymfm's engine, BSD-3-Clause).
 *
 *   - four FM channels (1, 2, 4, 5 of six) with the LFO, stereo and the
 *     channel 3 special mode;
 *   - six ADPCM-A channels (18.5 kHz), one ADPCM-B (delta-T) channel;
 *   - the SSG.
 *
 * Left out: the timers, the status and the end-of-sample flags (ng_ym.c
 * keeps them, in step with the Z80; this only plays the register writes).
 * Timer A's expiry comes in as ng_fm_timer_a(), for the CSM key-on.
 *
 * fm.cpp scales the phase, envelope, LFO and ADPCM steps to the output rate,
 * so it need not be the chip's clock / 144: rendering at 44.1 kHz costs a
 * fifth less than at 55.5 kHz.
 */
#ifndef NG_FM_H
#define NG_FM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* clock: the chip's (8 MHz); rate: the output rate. va and vb are the
 * samples of ADPCM-A and ADPCM-B (vb NULL: those of A). */
void ng_fm_init(uint32_t clock, uint32_t rate, const uint8_t *va, uint32_t va_size, const uint8_t *vb,
                uint32_t vb_size);
void ng_fm_reset(void);

/* a register write: reg 0x000-0x0ff on port 0, 0x100-0x1ff on port 1 */
void ng_fm_write(unsigned reg, uint8_t data);
/* timer A expired (CSM) */
void ng_fm_timer_a(void);

/* n stereo samples (left, right) into out, replacing what is there. The
 * gains are Q12: the FM and ADPCM (fm.cpp's mix, to each side) and the SSG
 * (mono, to both). */
void ng_fm_render(int16_t *out, int n, int fm_gain_q12, int ssg_gain_q12);

#ifdef __cplusplus
}
#endif

#endif
