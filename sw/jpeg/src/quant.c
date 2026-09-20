/* Quantise + zigzag, divider-free (BENCH kernel row: clip/requantise family;
 * contract 3 in host/gen_tables.py).
 *
 *   s = c >> 15                      all-ones iff c < 0     (psrai.h)
 *   a = (c ^ s) - s                  = |c|                  (xor + psub.h)
 *   m = ((a + Q/2) * RECIP) >> 16    = (|c| + Q/2) / Q      (padd.h + pmulh.h)
 *   q = (m ^ s) - s                  = sign(c) * m          (xor + psub.h)
 *
 * i.e. round-half-away-from-zero division by the quantiser, with no divider in
 * the core: RECIP[k] = ceil(2^16/Q[k]) and the identity is verified
 * exhaustively by the generator over the entire 12-bit coefficient range, so
 * this is the only implementation, not an optimisation. The branchless
 * abs/sign-restore pair is written identically in both paths, which is what
 * makes scalar and packed bit-identical.
 *
 * The zigzag permutation is a scatter on store and stays inside the stage --
 * it is part of the stage's work, not something to hide outside the region.
 * No SWAR path: per-lane high multiplies against per-position constants have
 * no honest 32-bit trick (README).
 */
#include "jpeg.h"
#include "jpeg_tables.h"

#if defined(BENCH_IMPL_INTRINSICS)
#include "riscv_packed_simd.h"

#if __riscv_xlen == 64
#define JPEG_QUANT_LANES 4u
#define VLOAD  __riscv_pld_i16x4
#define VSRA   __riscv_psra_s_i16x4
#define VADD   __riscv_padd_i16x4
#define VSUB   __riscv_psub_i16x4
#define VMULH  __riscv_pmulh_i16x4
typedef int16x4_t jpeg_qvec_t;
#else
#define JPEG_QUANT_LANES 2u
#define VLOAD  __riscv_pld_i16x2
#define VSRA   __riscv_psra_s_i16x2
#define VADD   __riscv_padd_i16x2
#define VSUB   __riscv_psub_i16x2
#define VMULH  __riscv_pmulh_i16x2
typedef int16x2_t jpeg_qvec_t;
#endif

static inline void quant_block(const int16_t *src, int16_t *dst,
                               const int16_t *bias, const int16_t *recip)
{
    for (unsigned k = 0; k < 64; k += JPEG_QUANT_LANES) {
        const jpeg_qvec_t c = VLOAD((int16_t *)src + k);
        const jpeg_qvec_t s = VSRA(c, 15);
        const jpeg_qvec_t a = VSUB(c ^ s, s);
        const jpeg_qvec_t m = VMULH(VADD(a, VLOAD((int16_t *)bias + k)),
                                    VLOAD((int16_t *)recip + k));
        const jpeg_qvec_t q = VSUB(m ^ s, s);
        for (unsigned l = 0; l < JPEG_QUANT_LANES; l++)
            dst[jpeg_zigzag_inv[k + l]] = q[l];
    }
}

#else /* scalar (and swar) */

static inline void quant_block(const int16_t *src, int16_t *dst,
                               const int16_t *bias, const int16_t *recip)
{
    for (unsigned k = 0; k < 64; k++) {
        const int32_t c = src[k];
        const int32_t s = jpeg_sign16(c);
        const int32_t a = jpeg_applysign(c, s);
        const int32_t m = ((a + bias[k]) * recip[k]) >> JPEG_QUANT_SHIFT;
        dst[jpeg_zigzag_inv[k]] = (int16_t)jpeg_applysign(m, s);
    }
}

#endif

void jpeg_quant_mcu(const jpeg_block_t in[JPEG_BLOCKS_PER_MCU],
                    jpeg_block_t out[JPEG_BLOCKS_PER_MCU])
{
    for (unsigned b = 0; b < JPEG_BLOCKS_PER_MCU; b++) {
        const unsigned t = (b < 4u) ? 0u : 1u;    /* luma / chroma table */
        quant_block(in[b], out[b], jpeg_qbias[t], jpeg_recip[t]);
    }
}
