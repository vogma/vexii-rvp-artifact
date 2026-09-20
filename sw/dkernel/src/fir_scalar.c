/* dkernel Q31 FIR -- scalar baseline.
 *
 * Idiomatic portable C, left to -O3 (established policy: the baseline is
 * never hand-shaped). Per MAC on RV32 gcc emits mul+mulh plus the 64-bit
 * add; on RV64 (int64)x*c is a single mul+add. The k-loop runs both arrays
 * forward (k -> t-1-k is CMSIS's sum reindexed); reassociation by the
 * compiler is bit-exact under the §1 gain bound. The final `acc >> 31` is
 * a constant 64-bit shift, inlined by gcc -- the app.mk readelf guard
 * catches any libgcc/RVC fallback.
 */
#include "fir.h"

#ifdef BENCH_IMPL_SCALAR

void fir_q31(int32_t *restrict y, const int32_t *restrict x,
             const int32_t *restrict c, int n, int t)
{
    for (int j = 0; j <= n - t; j++) {
        int64_t acc = 0;
        for (int k = 0; k < t; k++)
            acc += (int64_t)x[j + k] * (int64_t)c[t - 1 - k];
        y[j] = (int32_t)(acc >> 31);
    }
}

#endif /* BENCH_IMPL_SCALAR */
