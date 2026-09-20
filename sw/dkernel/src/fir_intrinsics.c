/* dkernel Q31 FIR -- RVP intrinsics variant.
 *
 * One __riscv_macc_w00_i64 per MAC: RV32 `wmacc` (64-bit accumulate into
 * the even/odd pair, acc pinned to a0:a1 and operands to a6:a7 by the
 * header's fixed-register .word form), RV64 `macc.w00` (single register).
 * Selftest-proven on both XLENs (intrinsics_test32/64 c0/c1 rows).
 *
 * Single dependent accumulator chain BY DESIGN (§3): that is the cleanest
 * trial of the implemented pair mechanism, and any mul-latency stall is
 * part of the honest verdict. Do not "fix" it with multiple C accumulator
 * variables -- the a0:a1 pinning just shuttles them all through the same
 * pair via mv's.
 *
 * lane0(): .w00 multiplies word lane 0 of each operand, so a scalar int32
 * is punned into the low lane. Sign-extension is deliberate -- free on
 * RV64 (lw already sign-extends, no zext needed) and the high half is
 * dead code on RV32 (the .word form consumes only the low register).
 */
#include "fir.h"

#ifdef BENCH_IMPL_INTRINSICS

#include "riscv_packed_simd.h"

static inline int32x2_t lane0(int32_t v)
{
    uint64_t u = (uint64_t)(int64_t)v;
    return __RVP_PUN(int32x2_t, u);
}

void fir_q31(int32_t *restrict y, const int32_t *restrict x,
             const int32_t *restrict c, int n, int t)
{
    for (int j = 0; j <= n - t; j++) {
        int64_t acc = 0;
        for (int k = 0; k < t; k++)
            acc = __riscv_macc_w00_i64(acc, lane0(x[j + k]),
                                       lane0(c[t - 1 - k]));
        y[j] = (int32_t)(acc >> 31);
    }
}

#endif /* BENCH_IMPL_INTRINSICS */
