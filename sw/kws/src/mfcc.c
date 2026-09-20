/* mfcc.c — Q15/int32 MFCC front end, scalar reference implementation.
 *
 * Fixed-point mirror of the mlcommons/tiny KWS preprocessing
 * (get_dataset.py, feature_type=mfcc); all tables and constants come from
 * data/{kws_model.h,mfcc_tables.c}. The reference's peak normalization
 * (audio /= max(audio), computed over the un-padded clip) is division-free
 * here: it is folded into the log stage via
 *     ln(mel/m + 1e-6) = ln(mel_raw + m*1e-6) - ln(m).
 *
 * Numeric contract — every build variant must be bit-exact to this:
 *   window   w = (pcm * hann_q14 + 32) >> 6        x2^8 prescale, |w| < 2^23
 *   fft      radix-2 DIT, int32, twiddle mul Q15 rounded (+2^14, >>15),
 *            butterfly (a +/- t) >> 1 arithmetic; k==0 exact passthrough.
 *            After 9 stages X_int = X_raw(pcm-scale) / 2.
 *   mag      round(sqrt(re^2 + im^2))              int64 squares, rounded isqrt
 *   mel      sum of Q15 weights * mag, uint64      mel_int = 2^14 * mel_raw
 *   logmel   q16 = ln(mel_int + (m*KWS_MEL_EPS_Q24 >> 24))
 *                  - KWS_MEL_INT_LOG2*ln2 - ln(m);   v == 0 -> KWS_LOG_EPS_Q16.
 *            ln(v) = e*KWS_LN2_Q16 + LUT(257 entries, Q16) with rounded
 *            linear interpolation over the 16 fraction bits below the index.
 *   dct      q31 = sum(dct_q15[k][b] * logmel_q16[b]), int64 accumulator
 *   int8     clamp(trunc_toward_zero(q31 * KWS_FEAT_INV_SCALE_Q16 / 2^47)
 *                  + KWS_FEAT_ZP)  — trunc mirrors the reference protocol's
 *            numpy int8 cast (eval_quantized_model.py).
 *
 * No divide instruction anywhere (the core has none); no libc.
 */
#include "kws.h"

/* Workspace (file-scope: counted in the README's memory budget, keeps the
 * 8 KiB stack out of play). aligned(8) lets the intrinsics window path (and
 * gcc's store merging) use doubleword stores; it is layout-only, no numeric
 * effect on any variant. */
static int32_t fft_re[KWS_FFT_N] __attribute__((aligned(8)));
static int32_t fft_im[KWS_FFT_N] __attribute__((aligned(8)));
static uint32_t mag[KWS_NUM_BINS];
static int32_t logmel[KWS_MEL_BINS];

#ifdef BENCH_IMPL_INTRINSICS
/* Packed windowing (BENCH plan §3, KWS intrinsics step 2).
 *
 * The window multiply is the only MFCC stage whose numeric contract fits
 * 16-bit lanes (int16 pcm x int16 Q14 Hann -> int32); everything downstream
 * (FFT twiddle muls, magnitude squares, mel and DCT accumulators) needs
 * int32/int64 intermediates, so those stages stay on the shared scalar code
 * in all variants.
 *
 * Bit-exactness: mul.h00/mul.h11 (RV32) and pmacc.w.h00/.h11 (RV64) form the
 * full sext16*sext16 product per 32-bit lane — the identical int32 value as
 * the scalar (int32_t)x[i] * kws_hann_q14[i] (|product| < 2^29, neither side
 * can wrap; the +32 bias folded into the RV64 accumulator cannot wrap
 * either), and psra.ws / scalar >> apply the same arithmetic shift. So the
 * fft_re image is bit-identical to the scalar loop's.
 *
 * Alignment contract: frame bases sit at f*KWS_FRAME_STRIDE int16s from the
 * clip start (STRIDE % 4 == 0 keeps them 8-byte aligned, asserted below);
 * the pcm clips (u*_pcm) and kws_hann_q14 are emitted aligned(8) by
 * export_data.py.
 */
#include "riscv_packed_simd.h"

_Static_assert((KWS_FRAME_LEN % 4) == 0, "window loop unrolls by 4 (rv64) / 2 (rv32)");
_Static_assert((KWS_FRAME_STRIDE % 4) == 0, "frame bases must stay 8-byte aligned");

#if __riscv_xlen == 32
/* Place an int16x2 in the low half of an int16x4. The RV32 mul.h00/mul.h11
 * encodings read only the low 32 bits of their operands, so the (zero)
 * upper half is dead and costs nothing after optimization. */
static inline int16x4_t mfcc_lo2(int16x2_t v)
{
    union { int16x2_t v2; uint32_t u32; } lo = { .v2 = v };
    union { uint64_t u64; int16x4_t v4; } w = { .u64 = lo.u32 };
    return w.v4;
}
#endif

static inline void mfcc_window_rvp(const int16_t *x)
{
#if __riscv_xlen == 64
    const int32x2_t bias = {32, 32};
    for (int i = 0; i < KWS_FRAME_LEN; i += 4) {
        const int16x4_t xv = __riscv_pld_i16x4((int16_t *)&x[i]);
        const int16x4_t hv = __riscv_pld_i16x4((int16_t *)&kws_hann_q14[i]);
        /* lane interleave: h00 -> elements 0,2; h11 -> elements 1,3 */
        int32x2_t a02 = __riscv_pmacc_h00_i32x2(bias, xv, hv);
        int32x2_t a13 = __riscv_pmacc_h11_i32x2(bias, xv, hv);
        a02 = __riscv_psra_s_i32x2(a02, 6);
        a13 = __riscv_psra_s_i32x2(a13, 6);
        fft_re[i]     = a02[0];
        fft_re[i + 1] = a13[0];
        fft_re[i + 2] = a02[1];
        fft_re[i + 3] = a13[1];
        fft_im[i]     = 0;
        fft_im[i + 1] = 0;
        fft_im[i + 2] = 0;
        fft_im[i + 3] = 0;
    }
#else
    for (int i = 0; i < KWS_FRAME_LEN; i += 2) {
        const int16x4_t xv = mfcc_lo2(__riscv_pld_i16x2((int16_t *)&x[i]));
        const int16x4_t hv =
            mfcc_lo2(__riscv_pld_i16x2((int16_t *)&kws_hann_q14[i]));
        const int32x2_t p0 = __riscv_pmul_h00_i32x2(xv, hv);
        const int32x2_t p1 = __riscv_pmul_h11_i32x2(xv, hv);
        fft_re[i]     = (p0[0] + 32) >> 6;
        fft_re[i + 1] = (p1[0] + 32) >> 6;
        fft_im[i]     = 0;
        fft_im[i + 1] = 0;
    }
#endif
}
#endif /* BENCH_IMPL_INTRINSICS */

/* floor(sqrt(x)) via shift-subtract, then round to nearest
 * ((r+1)^2 is closer iff remainder > r). */
static uint32_t isqrt64_rounded(uint64_t x)
{
    uint64_t r = 0, bit = 1ULL << 62;
    while (bit > x)
        bit >>= 2;
    while (bit) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r + (x > r);
}

/* ln(v) in Q16 for v >= 1: v = 2^e * (1 + f), ln = e*ln2 + interp(LUT). */
static int32_t ln_q16_u64(uint64_t v)
{
    int e = 63 - __builtin_clzll(v);
    uint64_t norm = (e >= 24) ? (v >> (e - 24)) : (v << (24 - e));
    uint32_t f_q24 = (uint32_t)norm - (1u << 24);
    uint32_t i = f_q24 >> 16;
    uint32_t r = f_q24 & 0xFFFFu;
    int32_t l0 = kws_lnlut_q16[i];
    uint32_t d = (uint32_t)(kws_lnlut_q16[i + 1] - l0);
    return e * KWS_LN2_Q16 + l0 + (int32_t)((d * r + 32768u) >> 16);
}

void kws_mfcc(const int16_t audio[KWS_AUDIO_SAMPLES], int32_t n_samples,
              int8_t feats[KWS_NUM_FRAMES][KWS_NUM_MFCC])
{
    /* Peak of the reference normalization: max (not abs-max!) over the
     * un-padded clip. m < 1 cannot be normalized by the reference either
     * (divide by <= 0); clamp so the log identity stays defined — the host
     * accuracy driver counts how often this fires (expected: never). */
    int32_t m = 1;
    for (int32_t i = 0; i < n_samples; i++)
        if (audio[i] > m)
            m = audio[i];

    const int32_t lnm = ln_q16_u64((uint64_t)m);
    const int32_t ofs = (int32_t)(((int64_t)m * KWS_MEL_EPS_Q24) >> 24);
    const int32_t lsub = KWS_MEL_INT_LOG2 * KWS_LN2_Q16 + lnm;

    for (int f = 0; f < KWS_NUM_FRAMES; f++) {
        const int16_t *x = &audio[f * KWS_FRAME_STRIDE];

#ifdef BENCH_IMPL_INTRINSICS
        mfcc_window_rvp(x);
#else
        for (int i = 0; i < KWS_FRAME_LEN; i++) {
            fft_re[i] = ((int32_t)x[i] * kws_hann_q14[i] + 32) >> 6;
            fft_im[i] = 0;
        }
#endif
        for (int i = KWS_FRAME_LEN; i < KWS_FFT_N; i++) {
            fft_re[i] = 0;
            fft_im[i] = 0;
        }

        /* Bit-reverse permutation (im is identically zero here). */
        for (int i = 0; i < KWS_FFT_N; i++) {
            int j = kws_bitrev[i];
            if (j > i) {
                int32_t t = fft_re[i];
                fft_re[i] = fft_re[j];
                fft_re[j] = t;
            }
        }

        for (int half = 1, step = KWS_FFT_N >> 1; half < KWS_FFT_N;
             half <<= 1, step >>= 1) {
            for (int base = 0; base < KWS_FFT_N; base += 2 * half) {
                int k = 0;
                for (int j = 0; j < half; j++, k += step) {
                    const int ia = base + j, ib = ia + half;
                    const int32_t ar = fft_re[ia], ai = fft_im[ia];
                    const int32_t br = fft_re[ib], bi = fft_im[ib];
                    int32_t tr, ti;
                    if (k == 0) {
                        tr = br;
                        ti = bi;
                    } else {
                        const int32_t c = kws_twid_cos_q15[k];
                        const int32_t s = kws_twid_sin_q15[k];
                        tr = (int32_t)(((int64_t)br * c + (int64_t)bi * s
                                        + (1 << 14)) >> 15);
                        ti = (int32_t)(((int64_t)bi * c - (int64_t)br * s
                                        + (1 << 14)) >> 15);
                    }
                    fft_re[ia] = (ar + tr) >> 1;
                    fft_im[ia] = (ai + ti) >> 1;
                    fft_re[ib] = (ar - tr) >> 1;
                    fft_im[ib] = (ai - ti) >> 1;
                }
            }
        }

        /* Magnitude. Bin 0 is never read: the reference mel matrix zeroes
         * its DC row, so every kws_mel_first[b] >= 1. */
        mag[0] = 0;
        for (int b = 1; b < KWS_NUM_BINS; b++) {
            const int64_t re = fft_re[b], im = fft_im[b];
            mag[b] = isqrt64_rounded((uint64_t)(re * re + im * im));
        }

        for (int b = 0; b < KWS_MEL_BINS; b++) {
            const int16_t *w = &kws_mel_w_q15[kws_mel_off[b]];
            const uint32_t *mg = &mag[kws_mel_first[b]];
            const int len = kws_mel_len[b];
            uint64_t acc = 0;
            for (int i = 0; i < len; i++)
                acc += (uint64_t)(uint32_t)w[i] * mg[i];
            const uint64_t v = acc + (uint64_t)(uint32_t)ofs;
            logmel[b] = (v == 0) ? KWS_LOG_EPS_Q16 : ln_q16_u64(v) - lsub;
        }

        for (int k = 0; k < KWS_NUM_MFCC; k++) {
            int64_t acc = 0;
            for (int b = 0; b < KWS_MEL_BINS; b++)
                acc += (int64_t)kws_dct_q15[k][b] * logmel[b];
            /* acc = mfcc * 2^31; |acc| * inv_scale < 2^57, no overflow. */
            const int64_t t = acc * KWS_FEAT_INV_SCALE_Q16;
            int32_t q = (int32_t)(t >= 0 ? (t >> 47) : -((-t) >> 47));
            q += KWS_FEAT_ZP;
            if (q < -128) q = -128;
            if (q > 127) q = 127;
            feats[f][k] = (int8_t)q;
        }
    }
}
