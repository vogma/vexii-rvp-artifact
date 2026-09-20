/* Rational 2:3 polyphase FIR resampler, 48 kHz -> 32 kHz (BENCH kernel row:
 * Q15 FIR, `pm2add` family).
 *
 * Index derivation (host/gen_coeffs.py designs the 48-tap prototype H on the
 * x2-upsampled 96 kHz grid): output m uses input base n0 = floor(3m/2) and
 * phase m&1 — phase A = H[0,2,..,46] for even m, phase B = H[1,3,..,47] for
 * odd m — with y[m] = sum_k h_phase[k] * x[n0 - k], k = 0..23.
 *
 * Frozen per-output semantics:
 *   acc = sum_k h[k]*x[n0-k]          full 16x16 products, int32, wrap-free
 *                                     because sum|h| < 2^16 (generator assert)
 *   y   = sat16((acc + 2^14) >> 15)
 *
 * Wrap-freedom makes the summation order irrelevant, so the scalar loop and
 * the packed pm2adda.hx pair chain are exactly equal.
 *
 * Block contract: input_frames must be a multiple of 3 and at most one block;
 * state->delay[0..HISTORY-1] carries the last HISTORY input samples between
 * blocks (blocks are ratio-aligned, so the phase always re-enters at 0).
 * There is no honest 32-bit SWAR dual-MAC, so swar compiles the scalar path.
 */
#include "audio.h"
#include "audio_q15.h"

#if defined(BENCH_IMPL_INTRINSICS)
#include "riscv_packed_simd.h"

/* Vector views of int16_t storage: may_alias keeps -O3's type-based alias
 * analysis from reordering the buffer fills against the packed loads. */
typedef int16x2_t audio_v16x2_ma __attribute__((may_alias));

/* The packed loop loads sample pairs {x[s], x[s+1]} with one 32-bit load, so
 * the pair base must be 4-byte aligned. Pair k of output m starts at sample
 * s_lo = n0-1-2k; its index in the extended block, n0+HISTORY-1-2k, has the
 * parity of n0 = floor(3m/2), which cycles even,odd,odd,even over m mod 4.
 * The extended block is therefore kept twice — buf0, and buf1 shifted by one
 * slot — and each output picks the copy where its pairs are aligned.
 * Building both copies is resampler work and stays inside the measured
 * region. Cross form pm2adda.hx pairs {x[s_lo], x[s_lo+1]} with the coeff
 * pair {h[2k], h[2k+1]}: x[s_lo]*h[2k+1] + x[s_lo+1]*h[2k], which is exactly
 * taps 2k+1 and 2k. */
unsigned audio_resample_process(audio_resampler_state_t *state,
                                const int16_t coeff[AUDIO_RESAMP_PHASES]
                                                   [AUDIO_RESAMP_TAPS_PER_PHASE],
                                const int16_t *input, unsigned input_frames,
                                int16_t *output, unsigned output_capacity)
{
    const unsigned out_frames = input_frames / 3u * 2u;
    if ((input_frames % 3u) != 0u ||
        input_frames > AUDIO_BLOCK_INPUT_FRAMES ||
        out_frames > output_capacity)
        return 0;

    int16_t buf0[AUDIO_RESAMP_HISTORY + AUDIO_BLOCK_INPUT_FRAMES]
        __attribute__((aligned(4)));
    int16_t buf1[AUDIO_RESAMP_HISTORY + AUDIO_BLOCK_INPUT_FRAMES + 1u]
        __attribute__((aligned(4)));

    buf1[0] = 0;
    for (unsigned i = 0; i < AUDIO_RESAMP_HISTORY; i++) {
        buf0[i] = state->delay[i];
        buf1[i + 1u] = state->delay[i];
    }
    for (unsigned i = 0; i < input_frames; i++) {
        buf0[AUDIO_RESAMP_HISTORY + i] = input[i];
        buf1[AUDIO_RESAMP_HISTORY + 1u + i] = input[i];
    }

    for (unsigned m = 0; m < out_frames; m++) {
        const audio_v16x2_ma *hp = (const audio_v16x2_ma *)coeff[m & 1u];
        const unsigned n0 = 3u * m / 2u;
        const unsigned top = n0 + AUDIO_RESAMP_HISTORY - 1u; /* pair k=0 base */
        const audio_v16x2_ma *xp = (n0 & 1u)
            ? (const audio_v16x2_ma *)&buf1[top + 1u]
            : (const audio_v16x2_ma *)&buf0[top];
        int32_t acc = 0;
        for (unsigned k = 0; k < AUDIO_RESAMP_TAPS_PER_PHASE / 2u; k++)
            acc = __riscv_pm2adda_x_i16x2(acc, xp[-(int)k], hp[k]);
        output[m] = (int16_t)__riscv_sati_i32((acc + (1 << 14)) >> 15, 16);
    }

    for (unsigned k = 0; k < AUDIO_RESAMP_HISTORY; k++)
        state->delay[k] = input[input_frames - AUDIO_RESAMP_HISTORY + k];
    state->head = 0;
    state->phase = 0;
    return out_frames;
}

#else /* scalar (and swar, which has no honest variant of this kernel) */

unsigned audio_resample_process(audio_resampler_state_t *state,
                                const int16_t coeff[AUDIO_RESAMP_PHASES]
                                                   [AUDIO_RESAMP_TAPS_PER_PHASE],
                                const int16_t *input, unsigned input_frames,
                                int16_t *output, unsigned output_capacity)
{
    const unsigned out_frames = input_frames / 3u * 2u;
    if ((input_frames % 3u) != 0u ||
        input_frames > AUDIO_BLOCK_INPUT_FRAMES ||
        out_frames > output_capacity)
        return 0;

    int16_t ext[AUDIO_RESAMP_HISTORY + AUDIO_BLOCK_INPUT_FRAMES];
    for (unsigned i = 0; i < AUDIO_RESAMP_HISTORY; i++)
        ext[i] = state->delay[i];
    for (unsigned i = 0; i < input_frames; i++)
        ext[AUDIO_RESAMP_HISTORY + i] = input[i];

    const int16_t *x = ext + AUDIO_RESAMP_HISTORY;
    for (unsigned m = 0; m < out_frames; m++) {
        const int16_t *h = coeff[m & 1u];
        const int16_t *p = x + 3u * m / 2u;   /* x[n0] */
        int32_t acc = 0;
        for (unsigned k = 0; k < AUDIO_RESAMP_TAPS_PER_PHASE; k++)
            acc += (int32_t)h[k] * p[-(int)k];
        output[m] = audio_sat16((acc + (1 << 14)) >> 15);
    }

    for (unsigned k = 0; k < AUDIO_RESAMP_HISTORY; k++)
        state->delay[k] = input[input_frames - AUDIO_RESAMP_HISTORY + k];
    state->head = 0;
    state->phase = 0;
    return out_frames;
}

#endif
