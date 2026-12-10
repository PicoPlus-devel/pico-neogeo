/*
 * The host harness's reference for the YM2610's sound: ymfm, at the FM
 * rate (8 MHz / 144). See ng_ymfm.cpp.
 */
#ifndef NG_YMFM_H
#define NG_YMFM_H

#include "ng_synth.h"

#ifdef __cplusplus
extern "C" {
#endif

void ng_ymfm_start(const uint8_t *va, uint32_t va_size, const uint8_t *vb, uint32_t vb_size, unsigned mask);
/* log->samples stereo samples at the FM rate */
int ng_ymfm_frame(const ng_ym_log_t *log, int16_t *out);

#ifdef __cplusplus
}
#endif

#endif
