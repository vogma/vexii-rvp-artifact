/* Internal fixed-point helpers shared by the audio stage kernels (and their
 * host golden build). These ARE the frozen scalar semantics documented in
 * host/gen_coeffs.py — change them only together with the generator and a
 * data/ + golden regeneration.
 */
#ifndef RVP_AUDIO_Q15_H
#define RVP_AUDIO_Q15_H

#include <stdint.h>

/* Rounded Q15 multiply-accumulate term: exactly one draft-P mqracc.hXY step
 * (the 32-bit accumulate wraps; the shift is arithmetic = floor). */
static inline int32_t audio_mac_q15r(int32_t acc, int32_t c, int32_t s)
{
    return acc + ((c * s + (1 << 14)) >> 15);
}

static inline int16_t audio_sat16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

#endif /* RVP_AUDIO_Q15_H */
