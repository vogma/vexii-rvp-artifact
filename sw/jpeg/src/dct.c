/* 8x8 forward DCT, row-column with the even/odd symmetry split
 * (BENCH kernel row: 8x8 DCT; contract 2 in host/gen_tables.py).
 *
 * One 8-point transform:
 *
 *   s[i] = x[i] + x[7-i]     d[i] = x[i] - x[7-i]        i = 0..3
 *   X[2k]   = (sum_i EVEN[k][i]*s[i] + 2^(S-1)) >> S
 *   X[2k+1] = (sum_i ODD [k][i]*d[i] + 2^(S-1)) >> S
 *
 * with S = JPEG_DCT_SHIFT1 for the row pass and JPEG_DCT_SHIFT2 for the column
 * pass. Each pass writes TRANSPOSED (out[u*8 + k] for input row k), so both
 * passes read 8 contiguous int16 and the second pass is the first one again --
 * no separate transpose, and the packed loads stay aligned.
 *
 * The even/odd matrix form is deliberate (plan section 1): AAN/Loeffler would
 * fold irrational scale factors into the quantiser reciprocals and entangle
 * the `dct` and `quant` stage semantics, while this form is four independent
 * 4-tap dots per half -- exactly one pm4adda.h each on RV64, two pm2adda.h on
 * RV32 -- around one padd.h/psub.h butterfly pair. The reversal x[7-i] is one
 * rev16 on RV64 and one ppairoe.h halfword swap per pair on RV32.
 *
 * Wrap-freedom and the int16 fit of every intermediate are proved over the
 * whole |x| <= 128 input box by gen_tables.py (dct_bounds), not assumed here.
 * No SWAR path: a 32-bit register cannot hold a 16x16 product per lane.
 */
#include "jpeg.h"
#include "jpeg_tables.h"

#if defined(BENCH_IMPL_INTRINSICS)
#include "riscv_packed_simd.h"

#if __riscv_xlen == 64

__attribute__((always_inline))
static inline void dct_pass(const int16_t *in, int16_t *out, unsigned shift)
{
    const int64_t round = (int64_t)1 << (shift - 1);

    for (unsigned k = 0; k < 8; k++) {
        const int16x4_t lo = __riscv_pld_i16x4((int16_t *)in + k * 8);
        /* rev16 gives {x7, x6, x5, x4} in one instruction. */
        const int16x4_t hi =
            __riscv_prev_i16x4(__riscv_pld_i16x4((int16_t *)in + k * 8 + 4));
        const int16x4_t s = __riscv_padd_i16x4(lo, hi);
        const int16x4_t d = __riscv_psub_i16x4(lo, hi);

        for (unsigned u = 0; u < 4; u++) {
            const int16x4_t e = __riscv_pld_i16x4((int16_t *)jpeg_dct_even[u]);
            const int16x4_t o = __riscv_pld_i16x4((int16_t *)jpeg_dct_odd[u]);
            out[(2 * u) * 8 + k] =
                (int16_t)((__riscv_pm4adda_i16x4(round, s, e)) >> shift);
            out[(2 * u + 1) * 8 + k] =
                (int16_t)((__riscv_pm4adda_i16x4(round, d, o)) >> shift);
        }
    }
}

#else /* RV32: 64-bit packed types are register pairs here, so stay 32-bit */

/* {v[1], v[0]} -- ppairoe.h takes the high half of rs1 and the low half of
 * rs2, so pairing a value with itself is a halfword swap. */
static inline int16x2_t swap16(int16x2_t v)
{
    return __riscv_ppairoe_i16x2(v, v);
}

__attribute__((always_inline))
static inline void dct_pass(const int16_t *in, int16_t *out, unsigned shift)
{
    const int32_t round = (int32_t)1 << (shift - 1);

    for (unsigned k = 0; k < 8; k++) {
        const int16_t *x = in + k * 8;
        const int16x2_t x01 = __riscv_pld_i16x2((int16_t *)x);
        const int16x2_t x23 = __riscv_pld_i16x2((int16_t *)x + 2);
        const int16x2_t r45 = swap16(__riscv_pld_i16x2((int16_t *)x + 4));
        const int16x2_t r67 = swap16(__riscv_pld_i16x2((int16_t *)x + 6));
        const int16x2_t s01 = __riscv_padd_i16x2(x01, r67);   /* x0+x7, x1+x6 */
        const int16x2_t s23 = __riscv_padd_i16x2(x23, r45);   /* x2+x5, x3+x4 */
        const int16x2_t d01 = __riscv_psub_i16x2(x01, r67);
        const int16x2_t d23 = __riscv_psub_i16x2(x23, r45);

        for (unsigned u = 0; u < 4; u++) {
            const int16x2_t e01 = __riscv_pld_i16x2((int16_t *)jpeg_dct_even[u]);
            const int16x2_t e23 = __riscv_pld_i16x2((int16_t *)jpeg_dct_even[u] + 2);
            const int16x2_t o01 = __riscv_pld_i16x2((int16_t *)jpeg_dct_odd[u]);
            const int16x2_t o23 = __riscv_pld_i16x2((int16_t *)jpeg_dct_odd[u] + 2);
            int32_t ae = __riscv_pm2adda_i16x2(round, s01, e01);
            int32_t ao = __riscv_pm2adda_i16x2(round, d01, o01);
            ae = __riscv_pm2adda_i16x2(ae, s23, e23);
            ao = __riscv_pm2adda_i16x2(ao, d23, o23);
            out[(2 * u) * 8 + k] = (int16_t)(ae >> shift);
            out[(2 * u + 1) * 8 + k] = (int16_t)(ao >> shift);
        }
    }
}

#endif

#else /* scalar (and swar) */

__attribute__((always_inline))
static inline void dct_pass(const int16_t *in, int16_t *out, unsigned shift)
{
    const int32_t round = (int32_t)1 << (shift - 1);

    for (unsigned k = 0; k < 8; k++) {
        const int16_t *x = in + k * 8;
        const int32_t s0 = x[0] + x[7], s1 = x[1] + x[6];
        const int32_t s2 = x[2] + x[5], s3 = x[3] + x[4];
        const int32_t d0 = x[0] - x[7], d1 = x[1] - x[6];
        const int32_t d2 = x[2] - x[5], d3 = x[3] - x[4];

        for (unsigned u = 0; u < 4; u++) {
            const int16_t *e = jpeg_dct_even[u];
            const int16_t *o = jpeg_dct_odd[u];
            const int32_t ae = round + e[0] * s0 + e[1] * s1
                                     + e[2] * s2 + e[3] * s3;
            const int32_t ao = round + o[0] * d0 + o[1] * d1
                                     + o[2] * d2 + o[3] * d3;
            out[(2 * u) * 8 + k] = (int16_t)(ae >> shift);
            out[(2 * u + 1) * 8 + k] = (int16_t)(ao >> shift);
        }
    }
}

#endif

void jpeg_dct_block(const int16_t in[64], int16_t out[64])
{
    int16_t tmp[64] __attribute__((aligned(8)));

    dct_pass(in, tmp, JPEG_DCT_SHIFT1);
    dct_pass(tmp, out, JPEG_DCT_SHIFT2);
}

void jpeg_dct_mcu(const jpeg_block_t in[JPEG_BLOCKS_PER_MCU],
                  jpeg_block_t out[JPEG_BLOCKS_PER_MCU])
{
    for (unsigned b = 0; b < JPEG_BLOCKS_PER_MCU; b++)
        jpeg_dct_block(in[b], out[b]);
}
