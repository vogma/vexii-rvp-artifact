/* Four-section cascaded Q15 biquad EQ (BENCH kernel row: Q15 biquad cascade,
 * `pmqacc` family).
 *
 * Frozen per-sample semantics (host/gen_coeffs.py docstring is the contract
 * record; coefficients are Q(15 - post_shift), na1/na2 pre-negated):
 *
 *   term(c, s) = (c*s + 2^14) >> 15                    (rounded, wrapping MAC)
 *   acc = term(b0,x0) + term(b1,x1) + term(b2,x2)
 *       + term(na1,y1) + term(na2,y2)
 *   y0  = sat16(acc << post_shift)
 *
 * Every term is one draft-P mqracc.hXY: rd += (rs1.hX * rs2.hY + 2^14) >> 15,
 * wrapping mod 2^32 — the add-only shape is why the feedback coefficients are
 * stored negated. |term| <= 32767, so the five-term sum never wraps and the
 * scalar and packed accumulation orders are exactly equal.
 *
 * There is no honest 32-bit SWAR trick for a chain of dependent 16x16 MACs,
 * so the swar build intentionally compiles the scalar path (README).
 */
#include "audio.h"
#include "audio_q15.h"

#if defined(BENCH_IMPL_INTRINSICS)
#include "riscv_packed_simd.h"

void audio_eq_process(audio_eq_state_t *state,
                      const audio_biquad_coeff_t coeff[AUDIO_EQ_SECTIONS],
                      const int16_t *input, int16_t *output, unsigned frames)
{
    const int16_t *in = input;

    for (unsigned s = 0; s < AUDIO_EQ_SECTIONS; s++) {
        const audio_biquad_coeff_t *c = &coeff[s];
        audio_biquad_delay_t *d = &state->section[s];
        const unsigned g = (unsigned)c->post_shift;
        /* {b0, 0}: mqracc.h00 reads only the low halves, the high halves are
         * don't-care — b0 as a plain sign-extended scalar punned to a pair. */
        const int16x2_t cb0 = __RVP_PUN(int16x2_t, (uint32_t)(int32_t)c->b0);
        const int16x2_t cb12 = { c->b1, c->b2 };
        const int16x2_t cna12 = { c->na1, c->na2 };
        int16x2_t x12 = { d->x1, d->x2 };
        int16x2_t y12 = { d->y1, d->y2 };

        for (unsigned i = 0; i < frames; i++) {
            const int32_t x0 = in[i];
            int32_t acc;
            acc = __riscv_mqracc_h00_i32(0, __RVP_PUN(int16x2_t, (uint32_t)x0),
                                         cb0);                    /* b0*x0  */
            acc = __riscv_mqracc_h00_i32(acc, x12, cb12);         /* b1*x1  */
            acc = __riscv_mqracc_h11_i32(acc, x12, cb12);         /* b2*x2  */
            acc = __riscv_mqracc_h00_i32(acc, y12, cna12);        /* na1*y1 */
            acc = __riscv_mqracc_h11_i32(acc, y12, cna12);        /* na2*y2 */
            const int32_t y0 =
                __riscv_sati_i32((int32_t)((uint32_t)acc << g), 16);
            /* Roll the delay pairs: {x0, x1} and {y0, y1} (pack keeps the low
             * half of each operand: rs1.h0 -> h0, rs2.h0 -> h1). */
            x12 = __riscv_ppaire_i16x2(__RVP_PUN(int16x2_t, (uint32_t)x0), x12);
            y12 = __riscv_ppaire_i16x2(__RVP_PUN(int16x2_t, (uint32_t)y0), y12);
            output[i] = (int16_t)y0;
        }

        d->x1 = x12[0]; d->x2 = x12[1];
        d->y1 = y12[0]; d->y2 = y12[1];
        in = output;    /* cascade continues in place */
    }
}

#else /* scalar (and swar, which has no honest variant of this kernel) */

void audio_eq_process(audio_eq_state_t *state,
                      const audio_biquad_coeff_t coeff[AUDIO_EQ_SECTIONS],
                      const int16_t *input, int16_t *output, unsigned frames)
{
    const int16_t *in = input;

    for (unsigned s = 0; s < AUDIO_EQ_SECTIONS; s++) {
        const audio_biquad_coeff_t *c = &coeff[s];
        audio_biquad_delay_t *d = &state->section[s];
        const int32_t b0 = c->b0, b1 = c->b1, b2 = c->b2;
        const int32_t na1 = c->na1, na2 = c->na2;
        const unsigned g = (unsigned)c->post_shift;
        int32_t x1 = d->x1, x2 = d->x2, y1 = d->y1, y2 = d->y2;

        for (unsigned i = 0; i < frames; i++) {
            const int32_t x0 = in[i];
            int32_t acc = 0;
            acc = audio_mac_q15r(acc, b0, x0);
            acc = audio_mac_q15r(acc, b1, x1);
            acc = audio_mac_q15r(acc, b2, x2);
            acc = audio_mac_q15r(acc, na1, y1);
            acc = audio_mac_q15r(acc, na2, y2);
            const int32_t y0 = audio_sat16((int32_t)((uint32_t)acc << g));
            x2 = x1; x1 = x0;
            y2 = y1; y1 = y0;
            output[i] = (int16_t)y0;
        }

        d->x1 = (int16_t)x1; d->x2 = (int16_t)x2;
        d->y1 = (int16_t)y1; d->y2 = (int16_t)y2;
        in = output;    /* cascade continues in place */
    }
}

#endif
