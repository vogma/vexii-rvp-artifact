/* Stateful soft limiter (BENCH kernel row: clip / fractional-multiply family).
 *
 * Frozen per-sample semantics (constants in data/audio_coeffs.c; the LUT knee
 * and time constants are designed in host/gen_coeffs.py):
 *
 *   a    = min(32767, |x|)
 *   env += ((a - env)*alpha + 2^14) >> 15     alpha = attack if a > env,
 *                                             else release; env in [0, 32767]
 *   idx  = env >> 10;  frac = env & 1023
 *   g    = lut[idx] + ((lut[idx+1] - lut[idx])*frac >> 10)
 *   gain += ((g - gain)*alpha_gain + 2^14) >> 15
 *   y    = (int16)((x*gain + 2^14) >> 15)
 *
 * The output step is exactly draft-P pmulqr.h (rounded Q15 multiply): gain is
 * in [0, 32767], so the pmulqr saturation case (-1.0 * -1.0) cannot occur and
 * the result provably fits int16 with no further clamp. The envelope/gain
 * recursion is serial by nature; the packed variant runs it in scalar form
 * and applies the gains two samples at a time through pmulqr.h.
 * The one-pole updates never overshoot: |step| <= |a - env| for any Q15
 * alpha, so env (and likewise gain) stays inside [0, 32767].
 */
#include "audio.h"
#include "audio_q15.h"

void audio_limiter_init(audio_limiter_state_t *state)
{
    state->envelope_q15 = 0;
    state->gain_q15 = 32767;    /* unity: leading audio is not faded in */
}

static inline int32_t limiter_env_gain(audio_limiter_state_t *state,
                                       const audio_limiter_coeff_t *coeff,
                                       int32_t x)
{
    int32_t a = x >= 0 ? x : -x;
    if (a > 32767)
        a = 32767;                       /* only x = -32768 */

    const int32_t alpha = a > state->envelope_q15 ? coeff->alpha_attack
                                                  : coeff->alpha_release;
    state->envelope_q15 +=
        ((a - state->envelope_q15) * alpha + (1 << 14)) >> 15;

    const unsigned idx = (unsigned)state->envelope_q15 >> 10;
    const int32_t frac = state->envelope_q15 & 1023;
    const int32_t lo = coeff->gain_lut[idx];
    const int32_t g = lo + (((coeff->gain_lut[idx + 1u] - lo) * frac) >> 10);

    state->gain_q15 += ((g - state->gain_q15) * coeff->alpha_gain
                        + (1 << 14)) >> 15;
    return state->gain_q15;
}

#if defined(BENCH_IMPL_INTRINSICS)
#include "riscv_packed_simd.h"

typedef int16x2_t audio_v16x2_ma __attribute__((may_alias));

void audio_limiter_process(audio_limiter_state_t *state,
                           const audio_limiter_coeff_t *coeff,
                           const int16_t *input, int16_t *output,
                           unsigned frames)
{
    /* Callers pass block-sized buffers: pairs are whole and 4-byte aligned. */
    const audio_v16x2_ma *in = (const audio_v16x2_ma *)input;
    audio_v16x2_ma *out = (audio_v16x2_ma *)output;

    for (unsigned i = 0; i < frames / 2u; i++) {
        const int16x2_t xx = in[i];
        const int32_t g0 = limiter_env_gain(state, coeff, xx[0]);
        const int32_t g1 = limiter_env_gain(state, coeff, xx[1]);
        const int16x2_t gg =
            __riscv_ppaire_i16x2(__RVP_PUN(int16x2_t, (uint32_t)g0),
                                 __RVP_PUN(int16x2_t, (uint32_t)g1));
        out[i] = __riscv_pmulqr_i16x2(xx, gg);
    }
}

#else /* scalar (and swar; the recursion leaves no honest SWAR variant) */

void audio_limiter_process(audio_limiter_state_t *state,
                           const audio_limiter_coeff_t *coeff,
                           const int16_t *input, int16_t *output,
                           unsigned frames)
{
    for (unsigned i = 0; i < frames; i++) {
        const int32_t x = input[i];
        const int32_t gain = limiter_env_gain(state, coeff, x);
        output[i] = (int16_t)((x * gain + (1 << 14)) >> 15);
    }
}

#endif
